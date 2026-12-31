/*
 * NVM Express: the solid-state disks that sit on the PCI bus themselves.
 *
 * One controller to an instance of the driver, up to eight of its namespaces
 * as /dev/c0d0 ... /dev/c0d7, one queue of commands for all of them.  Several
 * requests are in the device's hands at once, one to a worker thread; a
 * request goes straight from and to the memory of whoever asked, and only
 * what the hardware cannot address that way passes through a buffer.
 *
 * How it stays up:
 *
 * - A finished command is looked for on every interrupt, and also ten times a
 *   second while anything is outstanding.  If only the second finds them, the
 *   interrupts are not arriving - on a PC the line's number is the firmware's
 *   word - and the driver goes on without them.
 * - A command that has not come back in nvme_timeout milliseconds, or a
 *   controller that says it has failed, means a reset of the controller; what
 *   was outstanding is then sent again, a few times at most.
 * - A controller that does not come back from that is taken off the bus, so
 *   that it cannot write to memory which is no longer lent to it, and every
 *   request is refused from then on.
 *
 * Arguments: instance=N, the Nth controller; disk_ro=1, write nothing;
 * nvme_timeout=MS; nvme_poll=1, no interrupts.
 */
#include <minix/drivers.h>
#include <minix/blockdriver_mt.h>
#include <minix/drvlib.h>
#include <minix/spin.h>
#include <minix/sysutil.h>
#include <minix/timers.h>
#include <machine/pci.h>
#include <sys/ioc_disk.h>
#include <sys/mman.h>
#include <assert.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvme.h"

#define NVME_PAGE	4096
#define PAGE_OFF(a)	((a) & (NVME_PAGE - 1))

#define MAX_NS		8		/* a disk each; see <minix/drvlib.h> */
#define NS_WORKERS	4		/* requests at once, to a disk */
#define MAX_SLOTS	(MAX_NS * NS_WORKERS)
#define ADMIN_DEPTH	16
#define IO_DEPTH	64		/* what one page holds */
#define MAX_XFER	(1024 * 1024)	/* one command; PRPs fit in a page */
#define BOUNCE_SIZE	(64 * 1024)

#define NR_MINORS	(MAX_NS * DEV_PER_DRIVE)
#define NR_SUBMINORS	(MAX_NS * SUB_PER_DRIVE)

#define DEFAULT_TIMEOUT	30000		/* ms; a disk may think for long */
#define MAX_TRIES	3
#define LOST_LIMIT	3		/* interrupts missed before we give up */
#define POLL_SPIN	2000		/* us worth waiting for on the spot */

/* A queue pair.  The device writes cq and reads sq. */
struct queue {
	unsigned int id, depth;
	volatile struct nvme_cmd *sq;
	volatile struct nvme_cpl *cq;
	phys_bytes sq_phys, cq_phys;
	unsigned int tail, head;
	u16_t phase;
};

/* One command in flight, and the thread that waits for it. */
enum { SLOT_FREE, SLOT_TAKEN, SLOT_BUSY, SLOT_DONE, SLOT_RESET };
static struct slot {
	int state;
	int asleep;
	thread_id_t tid;
	u8_t gen;			/* tells this command from the last */
	u16_t status;
	clock_t sent;
	u64_t *prp;			/* a page: the PRP list, or a range */
	phys_bytes prp_phys;
	char *bounce;			/* made when first needed */
	phys_bytes bounce_phys;
} slots[MAX_SLOTS];

static struct ns {
	u32_t nsid;
	u64_t bytes;
	unsigned int lba_shift;
	int readonly;
	int open_count;
	struct device part[DEV_PER_DRIVE];
	struct device subpart[SUB_PER_DRIVE];
} ns_tab[MAX_NS];

static int instance, devind;
static volatile u8_t *regs;
static unsigned int db_stride;
static u32_t ready_us;			/* the controller's own limit */
static struct queue adminq, ioq;
static unsigned int nr_ns, nr_slots, ns_workers;
static u32_t max_xfer;
static int has_vwc, has_dsm;
static int irq_hook, have_irq, polling, lost;
static int dead, terminating, readonly;
static clock_t timeout_ticks;
static minix_timer_t tick_timer;
static int tick_set;

static int nvme_open(devminor_t minor, int access);
static int nvme_close(devminor_t minor);
static ssize_t nvme_transfer(devminor_t minor, int do_write, u64_t position,
	endpoint_t endpt, iovec_t *iovec, unsigned int count, int flags);
static int nvme_ioctl(devminor_t minor, unsigned long request,
	endpoint_t endpt, cp_grant_id_t grant, endpoint_t user_endpt);
static struct device *nvme_part(devminor_t minor);
static void nvme_intr(unsigned int mask);
static void nvme_alarm(clock_t stamp);
static int nvme_device(devminor_t minor, device_id_t *id);
static int nvme_flush(devminor_t minor);
static int nvme_discard(devminor_t minor, u64_t pos, u64_t len);

static struct blockdriver nvme_dtab = {
	.bdr_type	= BLOCKDRIVER_TYPE_DISK,
	.bdr_open	= nvme_open,
	.bdr_close	= nvme_close,
	.bdr_transfer	= nvme_transfer,
	.bdr_ioctl	= nvme_ioctl,
	.bdr_part	= nvme_part,
	.bdr_intr	= nvme_intr,
	.bdr_alarm	= nvme_alarm,
	.bdr_device	= nvme_device,
	.bdr_flush	= nvme_flush,
	.bdr_discard	= nvme_discard
};

/*===========================================================================*
 *				registers				     *
 *===========================================================================*/
static u32_t
reg_read(unsigned int off)
{
	return *(volatile u32_t *)(regs + off);
}

static void
reg_write(unsigned int off, u32_t val)
{
	*(volatile u32_t *)(regs + off) = val;
}

static void
reg_write64(unsigned int off, u64_t val)
{
	reg_write(off, (u32_t)val);
	reg_write(off + 4, (u32_t)(val >> 32));
}

/* What was written to memory is there before the device is told of it: the
 * processor keeps that order, the compiler is made to.
 */
static void
ring(unsigned int db, u32_t val)
{
	__asm__ __volatile__("" ::: "memory");
	reg_write(NVME_DOORBELLS + db * db_stride, val);
}

static void
bus_master(int on)
{
	u16_t cr = pci_attr_r16(devind, PCI_CR);

	pci_attr_w16(devind, PCI_CR, on ? cr | PCI_CR_MAST_EN :
	    cr & ~PCI_CR_MAST_EN);
}

/*===========================================================================*
 *				queues					     *
 *===========================================================================*/
static void
queue_reset(struct queue *q)
{
	q->tail = q->head = 0;
	q->phase = CPL_PHASE;
	memset((void *)q->sq, 0, q->depth * sizeof(q->sq[0]));
	memset((void *)q->cq, 0, q->depth * sizeof(q->cq[0]));
}

static void
queue_put(struct queue *q, const struct nvme_cmd *cmd)
{
	q->sq[q->tail] = *cmd;
	if (++q->tail == q->depth)
		q->tail = 0;
	ring(q->id * 2, q->tail);
}

/* Take one completion, if there is one. */
static int
queue_get(struct queue *q, struct nvme_cpl *cpl)
{
	u16_t status = q->cq[q->head].status;

	if ((status & CPL_PHASE) != q->phase)
		return 0;
	__asm__ __volatile__("" ::: "memory");
	*cpl = q->cq[q->head];
	if (++q->head == q->depth) {
		q->head = 0;
		q->phase ^= CPL_PHASE;
	}
	ring(q->id * 2 + 1, q->head);
	return 1;
}

/*
 * An administrative command, waited for on the spot.  There are few of them,
 * all at start-up or after a reset, when there is nothing else to do.
 */
static int
admin(struct nvme_cmd *cmd)
{
	static u16_t next_cid;
	struct nvme_cpl cpl;
	spin_t s;

	cmd->cid = ++next_cid;
	queue_put(&adminq, cmd);

	SPIN_FOR(&s, 10000000) {
		if (queue_get(&adminq, &cpl) && cpl.cid == cmd->cid) {
			if (ST_CODE(cpl.status) == 0)
				return OK;
			printf("nvme%d: admin command %02x: status %03x\n",
			    instance, cmd->opcode, ST_CODE(cpl.status));
			return EIO;
		}
		if (reg_read(NVME_CSTS) & CSTS_CFS)
			break;
	}
	printf("nvme%d: admin command %02x: no answer\n", instance,
	    cmd->opcode);
	return EIO;
}

/*===========================================================================*
 *				the controller				     *
 *===========================================================================*/
static int
wait_ready(u32_t want)
{
	u32_t csts;
	spin_t s;

	SPIN_FOR(&s, ready_us) {
		csts = reg_read(NVME_CSTS);
		if (csts == CSTS_GONE)
			break;
		if ((csts & CSTS_RDY) == want)
			return OK;
		if (want && (csts & CSTS_CFS))
			break;
	}
	printf("nvme%d: the controller does not %s (status %08x)\n", instance,
	    want ? "start" : "stop", reg_read(NVME_CSTS));
	return EIO;
}

/* Stop the controller.  When this has worked, it writes to memory no more. */
static int
controller_stop(void)
{
	reg_write(NVME_CC, reg_read(NVME_CC) & ~(CC_EN | CC_SHN_MASK));
	return wait_ready(0);
}

/* Bring the controller up, with empty queues. */
static int
controller_start(void)
{
	struct nvme_cmd cmd;
	int r;

	if ((r = controller_stop()) != OK)
		return r;

	queue_reset(&adminq);
	queue_reset(&ioq);
	bus_master(1);
	reg_write(NVME_AQA, (adminq.depth - 1) << 16 | (adminq.depth - 1));
	reg_write64(NVME_ASQ, adminq.sq_phys);
	reg_write64(NVME_ACQ, adminq.cq_phys);
	reg_write(NVME_CC, CC_EN | CC_IOSQES | CC_IOCQES);
	if ((r = wait_ready(CSTS_RDY)) != OK)
		return r;

	/* One pair of queues.  It is the least there can be, so a controller
	 * that will not talk about numbers has it all the same.
	 */
	memset(&cmd, 0, sizeof(cmd));
	cmd.opcode = ADM_SET_FEATURES;
	cmd.cdw10 = FEAT_NQUEUES;
	(void)admin(&cmd);

	memset(&cmd, 0, sizeof(cmd));
	cmd.opcode = ADM_CREATE_CQ;
	cmd.prp1 = ioq.cq_phys;
	cmd.cdw10 = (ioq.depth - 1) << 16 | ioq.id;
	cmd.cdw11 = QUEUE_CONTIG | (have_irq ? QUEUE_INTR : 0);
	if ((r = admin(&cmd)) != OK)
		return r;

	memset(&cmd, 0, sizeof(cmd));
	cmd.opcode = ADM_CREATE_SQ;
	cmd.prp1 = ioq.sq_phys;
	cmd.cdw10 = (ioq.depth - 1) << 16 | ioq.id;
	cmd.cdw11 = ioq.id << 16 | QUEUE_CONTIG;
	return admin(&cmd);
}

/* Tell the disk that the power is about to go. */
static void
controller_shutdown(void)
{
	if (dead)
		return;
	dead = 1;
	reg_write(NVME_CC, (reg_read(NVME_CC) & ~CC_SHN_MASK) |
	    CC_SHN_NORMAL);
	SPIN_UNTIL(CSTS_SHST(reg_read(NVME_CSTS)) == CSTS_SHST_DONE, 5000000);
	bus_master(0);
}

/*
 * Something is badly wrong.  Start the controller again and have every
 * waiting thread send its command again; whoever has done so too often gives
 * up.  Called from the main thread.
 */
static void
controller_recover(const char *why)
{
	unsigned int i;

	printf("nvme%d: %s, resetting the controller\n", instance, why);
	if (controller_start() != OK) {
		bus_master(0);
		dead = 1;
		printf("nvme%d: no use, the disk is gone\n", instance);
	}
	for (i = 0; i < nr_slots; i++) {
		if (slots[i].state != SLOT_BUSY)
			continue;
		slots[i].state = SLOT_RESET;
		if (slots[i].asleep)
			blockdriver_mt_wakeup(slots[i].tid);
	}
}

/*===========================================================================*
 *				completions				     *
 *===========================================================================*/
/* Collect what is finished and wake those who wait for it. */
static int
collect(void)
{
	struct nvme_cpl cpl;
	struct slot *sl;
	unsigned int i;
	int n = 0;

	if (dead)
		return 0;
	while (queue_get(&ioq, &cpl)) {
		n++;
		i = cpl.cid & 0xff;
		if (i >= nr_slots || slots[i].state != SLOT_BUSY ||
		    slots[i].gen != cpl.cid >> 8) {
			printf("nvme%d: an answer to nothing (%04x)\n",
			    instance, cpl.cid);
			continue;
		}
		sl = &slots[i];
		sl->status = cpl.status;
		sl->state = SLOT_DONE;
		if (sl->asleep)
			blockdriver_mt_wakeup(sl->tid);
	}
	return n;
}

static void
nvme_intr(unsigned int UNUSED(mask))
{
	/* The line stays off until we have looked; what finishes between the
	 * look and the "on" raises it again, or is a message (MSI) that the
	 * kernel has kept.  The second look costs a read of memory.
	 */
	if (collect() == 0 && lost > 0)
		lost--;
	if (sys_irqenable(&irq_hook) != OK)
		polling = 1;
	(void)collect();
}

static void
tick(int UNUSED(arg))
{
	unsigned int i;
	clock_t now;
	int busy = 0, late = 0;

	tick_set = 0;
	if (dead)
		return;

	if (collect() > 0 && !polling && ++lost >= LOST_LIMIT) {
		printf("nvme%d: no interrupts, going on without\n", instance);
		polling = 1;
	}

	now = getticks();
	for (i = 0; i < nr_slots; i++) {
		if (slots[i].state != SLOT_BUSY)
			continue;
		busy = 1;
		if (now - slots[i].sent > timeout_ticks)
			late = 1;
	}
	if (!busy)
		return;
	if (reg_read(NVME_CSTS) & CSTS_CFS)	/* also if nobody answers */
		controller_recover("the controller has failed");
	else if (late)
		controller_recover("no answer from the disk");
	else {
		set_timer(&tick_timer, polling ? 1 : (sys_hz() + 9) / 10,
		    tick, 0);
		tick_set = 1;
	}
}

static void
nvme_alarm(clock_t stamp)
{
	expire_timers(stamp);
}

/*===========================================================================*
 *				commands				     *
 *===========================================================================*/
static struct slot *
slot_get(void)
{
	unsigned int i;

	/* There are as many as there are threads. */
	for (i = 0; i < nr_slots; i++) {
		if (slots[i].state == SLOT_FREE) {
			slots[i].state = SLOT_TAKEN;
			slots[i].tid = blockdriver_mt_get_tid();
			return &slots[i];
		}
	}
	panic("nvme%d: more threads than commands", instance);
}

static void
slot_put(struct slot *sl)
{
	sl->state = SLOT_FREE;
}

/* Have a command carried out; try again where that may help. */
static int
command(struct slot *sl, struct nvme_cmd *cmd)
{
	unsigned int code;
	spin_t s;
	int try;

	for (try = 0; try < MAX_TRIES && !dead; try++) {
		cmd->cid = (u16_t)(++sl->gen << 8 | (sl - slots));
		sl->sent = getticks();
		sl->state = SLOT_BUSY;
		queue_put(&ioq, cmd);

		if (polling) {
			SPIN_FOR(&s, POLL_SPIN) {
				(void)collect();
				if (sl->state != SLOT_BUSY)
					break;
			}
		}
		if (sl->state == SLOT_BUSY && !tick_set) {
			set_timer(&tick_timer, polling ? 1 :
			    (sys_hz() + 9) / 10, tick, 0);
			tick_set = 1;
		}
		while (sl->state == SLOT_BUSY) {
			sl->asleep = 1;
			blockdriver_mt_sleep();
			sl->asleep = 0;
		}

		if (sl->state == SLOT_RESET)
			continue;
		if ((code = ST_CODE(sl->status)) == 0)
			return OK;
		printf("nvme%d: command %02x, namespace %u, block %llu: "
		    "status %03x\n", instance, cmd->opcode, cmd->nsid,
		    (unsigned long long)cmd->cdw11 << 32 | cmd->cdw10, code);
		if (code == SC_NS_READONLY)
			return EROFS;
		if (sl->status & ST_DNR)
			return EIO;
	}
	return EIO;
}

/*===========================================================================*
 *				minor devices				     *
 *===========================================================================*/
static struct ns *
map_minor(devminor_t minor, struct device **dvp)
{
	struct ns *ns;
	unsigned int m;

	if (minor >= 0 && minor < NR_MINORS) {
		ns = &ns_tab[minor / DEV_PER_DRIVE];
		*dvp = &ns->part[minor % DEV_PER_DRIVE];
	} else if ((m = (unsigned int)minor - MINOR_d0p0s0) < NR_SUBMINORS) {
		ns = &ns_tab[m / SUB_PER_DRIVE];
		*dvp = &ns->subpart[m % SUB_PER_DRIVE];
	} else
		return NULL;

	return ns < &ns_tab[nr_ns] ? ns : NULL;
}

static struct device *
nvme_part(devminor_t minor)
{
	struct device *dv;

	return map_minor(minor, &dv) != NULL ? dv : NULL;
}

static int
nvme_device(devminor_t minor, device_id_t *id)
{
	struct device *dv;
	struct ns *ns;

	if ((ns = map_minor(minor, &dv)) == NULL)
		return ENXIO;
	*id = ns - ns_tab;
	return OK;
}

/*===========================================================================*
 *				transfers				     *
 *===========================================================================*/
/* Where we are in the caller's buffers. */
struct cursor {
	endpoint_t endpt;
	const iovec_t *iov;
	unsigned int idx;
	vir_bytes off;
};

static void
advance(struct cursor *c, vir_bytes n)
{
	vir_bytes left;

	while (n > 0) {
		left = c->iov[c->idx].iov_size - c->off;
		if (n < left) {
			c->off += n;
			return;
		}
		n -= left;
		c->idx++;
		c->off = 0;
	}
}

/*
 * The library hands over an iovec_t either way: what the driver reads for
 * itself - the partition table - has a pointer in iov_addr, everyone else's
 * has a grant in the low half of it.
 */
static cp_grant_id_t
cursor_grant(const struct cursor *c, unsigned int idx)
{
	return ((const iovec_s_t *)c->iov)[idx].iov_grant;
}

/* Copy between the bounce buffer and the caller, and move on. */
static int
copy(struct cursor *c, char *buf, vir_bytes n, int do_write)
{
	vir_bytes chunk;
	void *ptr;
	int r;

	while (n > 0) {
		chunk = MIN(n, c->iov[c->idx].iov_size - c->off);
		if (c->endpt == SELF) {
			ptr = (void *)(c->iov[c->idx].iov_addr + c->off);
			if (do_write)
				memcpy(buf, ptr, chunk);
			else
				memcpy(ptr, buf, chunk);
			r = OK;
		} else if (do_write)
			r = sys_safecopyfrom(c->endpt,
			    cursor_grant(c, c->idx), c->off, (vir_bytes)buf,
			    chunk);
		else
			r = sys_safecopyto(c->endpt, cursor_grant(c, c->idx),
			    c->off, (vir_bytes)buf, chunk);
		if (r != OK)
			return r;
		advance(c, chunk);
		buf += chunk;
		n -= chunk;
	}
	return OK;
}

/*
 * Describe the caller's memory to the device, as much of it as one command
 * can take.  The first piece may begin anywhere on a 4-byte boundary; from
 * there on every page but the last is a whole one.  Returns the length, a
 * multiple of the block size, or zero if this memory will not do.
 */
static int
map_direct(struct slot *sl, struct cursor *c, vir_bytes left,
	unsigned int block, int do_write, struct nvme_cmd *cmd,
	vir_bytes *lenp)
{
	struct vumap_vir vir[NR_IOREQS];
	struct vumap_phys phys[MAPVEC_NR];
	vir_bytes size, len = 0, chunk;
	phys_bytes addr, end = 0;
	unsigned int i, n = 0, first;
	int r, vcnt = 0, pcnt = MAPVEC_NR;

	*lenp = 0;
	left = MIN(left, max_xfer);
	for (i = c->idx, size = 0; size < left; i++, vcnt++) {
		if (c->endpt == SELF)
			vir[vcnt].vv_addr = c->iov[i].iov_addr;
		else
			vir[vcnt].vv_grant = cursor_grant(c, i);
		chunk = c->iov[i].iov_size - (vcnt == 0 ? c->off : 0);
		chunk = MIN(chunk, left - size);
		size += chunk;
		vir[vcnt].vv_size = chunk + (vcnt == 0 ? c->off : 0);
	}

	if ((r = sys_vumap(c->endpt, vir, vcnt, c->off,
	    do_write ? VUA_READ : VUA_WRITE, phys, &pcnt)) != OK) {
		printf("nvme%d: cannot reach the memory of %d (%d)\n",
		    instance, c->endpt, r);
		return r;
	}

	/* n counts the pages; the first is the command's, the rest a list. */
	for (i = 0; i < (unsigned int)pcnt; i++) {
		addr = phys[i].vp_addr;
		size = phys[i].vp_size;
		if (n == 0 ? (addr & 3) != 0 :
		    addr != end && (PAGE_OFF(addr) || PAGE_OFF(end)))
			break;
		while (size > 0) {
			if (n == 0) {
				cmd->prp1 = addr;
				n++;
			} else if (PAGE_OFF(addr) == 0) {
				sl->prp[n - 1] = addr;
				n++;
			}
			chunk = MIN(size, NVME_PAGE - PAGE_OFF(addr));
			addr += chunk;
			size -= chunk;
			len += chunk;
		}
		end = addr;
	}

	/* Whole blocks only, and only the pages that they lie in: with two,
	 * the second takes the place of the list.
	 */
	len -= len % block;
	if (len == 0)
		return OK;
	first = NVME_PAGE - PAGE_OFF(cmd->prp1);
	n = len <= first ? 1 : 1 + (len - first + NVME_PAGE - 1) / NVME_PAGE;
	cmd->prp2 = n == 1 ? 0 : n == 2 ? sl->prp[0] : sl->prp_phys;
	*lenp = len;
	return OK;
}

/* The same for the slot's own buffer, which is contiguous and page-aligned. */
static void
map_bounce(struct slot *sl, vir_bytes len, struct nvme_cmd *cmd)
{
	unsigned int i, n = (len + NVME_PAGE - 1) / NVME_PAGE;

	cmd->prp1 = sl->bounce_phys;
	for (i = 1; i < n; i++)
		sl->prp[i - 1] = sl->bounce_phys + i * NVME_PAGE;
	cmd->prp2 = n == 1 ? 0 : n == 2 ? sl->prp[0] : sl->prp_phys;
}

static int
move(struct ns *ns, struct slot *sl, struct cursor *c, u64_t pos,
	vir_bytes size, int do_write, int flags)
{
	unsigned int block = 1U << ns->lba_shift;
	unsigned int head;
	vir_bytes done, len, n;
	struct nvme_cmd cmd;
	int r, bounce;

	for (done = 0; done < size; done += n, pos += n) {
		memset(&cmd, 0, sizeof(cmd));
		head = pos & (block - 1);
		len = 0;
		if (head == 0 && size - done >= block &&
		    (r = map_direct(sl, c, size - done, block, do_write, &cmd,
		    &len)) != OK)
			return r;
		n = len;
		if ((bounce = len == 0)) {
			/* Memory in odd pieces, or, reading, part of a block:
			 * the partition table of a disk with large ones.
			 */
			if (sl->bounce == NULL && (sl->bounce =
			    alloc_contig(BOUNCE_SIZE, AC_ALIGN4K,
			    &sl->bounce_phys)) == NULL)
				return ENOMEM;
			len = MIN(BOUNCE_SIZE, max_xfer);
			len = MIN(len, roundup(head + size - done, block));
			n = MIN(len - head, size - done);
			if (do_write &&
			    (r = copy(c, sl->bounce, n, 1)) != OK)
				return r;
			map_bounce(sl, len, &cmd);
		}

		cmd.opcode = do_write ? IO_WRITE : IO_READ;
		cmd.nsid = ns->nsid;
		cmd.cdw10 = (u32_t)(pos >> ns->lba_shift);
		cmd.cdw11 = (u32_t)(pos >> ns->lba_shift >> 32);
		cmd.cdw12 = (len >> ns->lba_shift) - 1;
		if (do_write && (flags & BDEV_FORCEWRITE))
			cmd.cdw12 |= RW_FUA;
		if ((r = command(sl, &cmd)) != OK)
			return r;

		if (!bounce)
			advance(c, n);
		else if (!do_write &&
		    (r = copy(c, sl->bounce + head, n, 0)) != OK)
			return r;
	}
	return OK;
}

static ssize_t
nvme_transfer(devminor_t minor, int do_write, u64_t position,
	endpoint_t endpt, iovec_t *iovec, unsigned int count, int flags)
{
	struct cursor c = { endpt, iovec, 0, 0 };
	struct device *dv;
	struct slot *sl;
	struct ns *ns;
	vir_bytes size;
	unsigned int i;
	int r;

	if ((ns = map_minor(minor, &dv)) == NULL)
		return ENXIO;
	if (do_write && (readonly || ns->readonly))
		return EROFS;
	if (count == 0 || count > NR_IOREQS)
		return EINVAL;

	for (i = 0, size = 0; i < count; i++) {
		if (iovec[i].iov_size == 0 ||
		    iovec[i].iov_size > (vir_bytes)INT_MAX - size)
			return EINVAL;
		size += iovec[i].iov_size;
	}

	if (position >= dv->dv_size)
		return 0;
	if (size > dv->dv_size - position)
		size = dv->dv_size - position;
	position += dv->dv_base;

	if (do_write && ((position | size) & ((1U << ns->lba_shift) - 1)))
		return EINVAL;

	sl = slot_get();
	r = move(ns, sl, &c, position, size, do_write, flags);
	slot_put(sl);

	return r != OK ? r : (ssize_t)size;
}

static int
flush(struct ns *ns)
{
	struct nvme_cmd cmd;
	struct slot *sl;
	int r;

	if (dead)
		return EIO;
	if (!has_vwc)		/* what is written is on the medium */
		return OK;

	memset(&cmd, 0, sizeof(cmd));
	cmd.opcode = IO_FLUSH;
	cmd.nsid = ns->nsid;
	sl = slot_get();
	r = command(sl, &cmd);
	slot_put(sl);
	return r;
}

static int
nvme_flush(devminor_t minor)
{
	struct device *dv;
	struct ns *ns;

	if ((ns = map_minor(minor, &dv)) == NULL)
		return ENXIO;
	return flush(ns);
}

static int
nvme_discard(devminor_t minor, u64_t pos, u64_t len)
{
	struct nvme_range *range;
	struct nvme_cmd cmd;
	struct device *dv;
	struct slot *sl;
	struct ns *ns;
	u64_t end, block, n;
	int r = OK;

	if ((ns = map_minor(minor, &dv)) == NULL)
		return ENXIO;
	if (readonly || ns->readonly)
		return EROFS;
	if (!has_dsm)
		return ENOTSUP;

	if (pos >= dv->dv_size)
		return OK;
	end = dv->dv_base + pos + MIN(len, dv->dv_size - pos);
	pos += dv->dv_base;

	/* Whole blocks inside the range, never one that sticks out. */
	block = (pos + (1U << ns->lba_shift) - 1) >> ns->lba_shift;
	end >>= ns->lba_shift;

	sl = slot_get();
	range = (struct nvme_range *)sl->prp;
	for ( ; r == OK && block < end; block += n) {
		n = MIN(end - block, 0x80000000U);
		range->attr = 0;
		range->nlb = (u32_t)n;
		range->slba = block;

		memset(&cmd, 0, sizeof(cmd));
		cmd.opcode = IO_DSM;
		cmd.nsid = ns->nsid;
		cmd.prp1 = sl->prp_phys;
		cmd.cdw10 = 0;			/* one range */
		cmd.cdw11 = DSM_DEALLOCATE;
		r = command(sl, &cmd);
	}
	slot_put(sl);
	return r;
}

/*===========================================================================*
 *				open and close				     *
 *===========================================================================*/
static int
nvme_open(devminor_t minor, int access)
{
	struct device *dv;
	struct ns *ns;

	if ((ns = map_minor(minor, &dv)) == NULL)
		return ENXIO;
	if (dead)
		return EIO;
	if ((access & BDEV_W_BIT) && (readonly || ns->readonly))
		return EACCES;

	if (ns->open_count == 0) {
		memset(ns->part, 0, sizeof(ns->part));
		memset(ns->subpart, 0, sizeof(ns->subpart));
		ns->part[0].dv_size = ns->bytes;
		partition_lba(&nvme_dtab, (ns - ns_tab) * DEV_PER_DRIVE,
		    1U << ns->lba_shift);
		blockdriver_mt_set_workers(ns - ns_tab, ns_workers);
	}
	ns->open_count++;
	return OK;
}

static int
nvme_close(devminor_t minor)
{
	struct device *dv;
	struct ns *ns;
	unsigned int i;

	if ((ns = map_minor(minor, &dv)) == NULL)
		return ENXIO;
	if (ns->open_count == 0)
		return EINVAL;
	if (--ns->open_count > 0)
		return OK;

	blockdriver_mt_set_workers(ns - ns_tab, 1);
	(void)flush(ns);

	if (terminating) {
		for (i = 0; i < nr_ns && ns_tab[i].open_count == 0; i++)
			;
		if (i == nr_ns) {
			controller_shutdown();
			blockdriver_mt_terminate();
		}
	}
	return OK;
}

static int
nvme_ioctl(devminor_t minor, unsigned long request, endpoint_t endpt,
	cp_grant_id_t grant, endpoint_t UNUSED(user_endpt))
{
	struct device *dv;
	struct ns *ns;
	int size;

	if ((ns = map_minor(minor, &dv)) == NULL)
		return ENXIO;

	switch (request) {
	case DIOCOPENCT:
		return sys_safecopyto(endpt, grant, 0,
		    (vir_bytes)&ns->open_count, sizeof(ns->open_count));
	case DIOCBLKSIZE:
		size = 1 << ns->lba_shift;
		return sys_safecopyto(endpt, grant, 0, (vir_bytes)&size,
		    sizeof(size));
	}
	return ENOTTY;
}

/*===========================================================================*
 *				start-up				     *
 *===========================================================================*/
static int
identify(u32_t cns, u32_t nsid, phys_bytes phys)
{
	struct nvme_cmd cmd;

	memset(&cmd, 0, sizeof(cmd));
	cmd.opcode = ADM_IDENTIFY;
	cmd.nsid = nsid;
	cmd.prp1 = phys;
	cmd.cdw10 = cns;
	return admin(&cmd);
}

static void
add_namespace(u32_t nsid, const u8_t *id)
{
	struct ns *ns = &ns_tab[nr_ns];
	u64_t blocks;
	u32_t format;

	memcpy(&blocks, id + IDN_NSZE, sizeof(blocks));
	if (blocks == 0)		/* a number without a namespace */
		return;
	memcpy(&format, id + IDN_LBAF + 4 * (id[IDN_FLBAS] & 0xf),
	    sizeof(format));
	if (LBAF_DS(format) < 9 || LBAF_DS(format) > 12 ||
	    LBAF_MS(format) != 0 || (id[IDN_DPS] & 7) != 0 ||
	    blocks >> (63 - LBAF_DS(format)) != 0) {
		printf("nvme%d: namespace %u is left alone: format %08x\n",
		    instance, nsid, format);
		return;
	}
	ns->nsid = nsid;
	ns->lba_shift = LBAF_DS(format);
	ns->bytes = blocks << ns->lba_shift;
	ns->readonly = id[IDN_NSATTR] & NSATTR_WP;
	printf("nvme%d: disk %u: %llu MB, blocks of %u bytes%s\n", instance,
	    nr_ns, (unsigned long long)(ns->bytes >> 20), 1U << ns->lba_shift,
	    readonly || ns->readonly ? ", read only" : "");
	nr_ns++;
}

static int
find_namespaces(void)
{
	char model[IDC_MN_LEN + 1];
	phys_bytes id_phys, list_phys;
	u32_t *list, last, nsid;
	u16_t oncs;
	unsigned int i;
	u8_t *id;
	int r;

	id = alloc_contig(NVME_PAGE, AC_ALIGN4K, &id_phys);
	list = alloc_contig(NVME_PAGE, AC_ALIGN4K, &list_phys);
	if (id == NULL || list == NULL)
		return ENOMEM;

	if ((r = identify(CNS_CTRL, 0, id_phys)) != OK)
		return r;
	memcpy(model, id + IDC_MN, IDC_MN_LEN);
	for (i = IDC_MN_LEN; i > 0 && (model[i - 1] == ' ' ||
	    model[i - 1] == '\0'); i--)
		;
	model[i] = '\0';
	max_xfer = MAX_XFER;
	if (id[IDC_MDTS] != 0 && id[IDC_MDTS] < 8)
		max_xfer = NVME_PAGE << id[IDC_MDTS];
	memcpy(&oncs, id + IDC_ONCS, sizeof(oncs));
	has_dsm = (oncs & ONCS_DSM) != 0;
	has_vwc = (id[IDC_VWC] & VWC_PRESENT) != 0;
	memcpy(&last, id + IDC_NN, sizeof(last));
	printf("nvme%d: %s, version %u.%u, %u KB at once%s%s\n", instance,
	    model, reg_read(NVME_VS) >> 16, (reg_read(NVME_VS) >> 8) & 0xff,
	    max_xfer / 1024, has_vwc ? ", write cache" : "",
	    polling ? ", no interrupts" : "");

	/* The numbers in use; a controller older than 1.1 has no list of
	 * them, and there they are the first ones.
	 */
	memset(list, 0, NVME_PAGE);
	if (reg_read(NVME_VS) < 0x00010100 ||
	    identify(CNS_ACTIVE, 0, list_phys) != OK) {
		for (i = 0; i < 1024 && i < last; i++)
			list[i] = i + 1;
	}
	for (i = 0; i < 1024 && nr_ns < MAX_NS; i++) {
		if ((nsid = list[i]) == 0)
			break;
		if (identify(CNS_NAMESPACE, nsid, id_phys) == OK)
			add_namespace(nsid, id);
	}

	free_contig(id, NVME_PAGE);
	free_contig(list, NVME_PAGE);
	if (nr_ns == 0) {
		printf("nvme%d: no disk that can be used\n", instance);
		return ENXIO;
	}
	return OK;
}

static int
probe(int skip)
{
	u16_t vid, did;
	int r;

	pci_init();
	for (r = pci_first_dev(&devind, &vid, &did); r > 0;
	    r = pci_next_dev(&devind, &vid, &did))
		if (skip-- == 0)
			return pci_reserve_ok(devind);
	return ENXIO;
}

static int
setup(void)
{
	phys_bytes phys;
	unsigned int i;
	u32_t size, need;
	u64_t base, cap;
	char *mem;
	int r, ioflag, irq;

	/* The last driver may have left commands behind.  Until the device
	 * has been stopped it had better not reach memory.
	 */
	bus_master(0);

	if ((r = pci_get_bar64(devind, PCI_BAR, &base, &size, &ioflag)) != OK)
		return r;
	if (ioflag || size < NVME_DOORBELLS + NVME_PAGE)
		return EINVAL;
	regs = vm_map_phys(SELF, (void *)(vir_bytes)base, size);
	if (regs == MAP_FAILED)
		return ENOMEM;

	cap = reg_read(NVME_CAP) | (u64_t)reg_read(NVME_CAP + 4) << 32;
	db_stride = 4 << CAP_DSTRD(cap);
	need = NVME_DOORBELLS + 4 * db_stride;
	if (cap == ~(u64_t)0 || need > size || CAP_MPSMIN(cap) != 0 ||
	    CAP_MQES(cap) == 0) {
		printf("nvme%d: cannot drive this one (%016llx)\n", instance,
		    (unsigned long long)cap);
		return ENXIO;
	}
	ready_us = (CAP_TO(cap) + 1) * 500000;

	adminq.id = 0;
	adminq.depth = MIN(ADMIN_DEPTH, CAP_MQES(cap) + 1);
	ioq.id = 1;
	ioq.depth = MIN(IO_DEPTH, CAP_MQES(cap) + 1);
	if ((mem = alloc_contig(4 * NVME_PAGE, AC_ALIGN4K, &phys)) == NULL)
		return ENOMEM;
	adminq.sq = (void *)mem;
	adminq.sq_phys = phys;
	adminq.cq = (void *)(mem + NVME_PAGE);
	adminq.cq_phys = phys + NVME_PAGE;
	ioq.sq = (void *)(mem + 2 * NVME_PAGE);
	ioq.sq_phys = phys + 2 * NVME_PAGE;
	ioq.cq = (void *)(mem + 3 * NVME_PAGE);
	ioq.cq_phys = phys + 3 * NVME_PAGE;

	irq = pci_attr_r8(devind, PCI_ILR);
	irq_hook = 0;
	if (!polling && irq != 0 && irq != 0xff &&
	    sys_irqsetpolicy(irq, 0, &irq_hook) == OK &&
	    sys_irqenable(&irq_hook) == OK)
		have_irq = 1;
	else
		polling = 1;

	if ((r = controller_start()) != OK || (r = find_namespaces()) != OK) {
		(void)controller_stop();
		bus_master(0);
		return r;
	}

	/* A queue is full with one entry unused. */
	nr_ns = MIN(nr_ns, ioq.depth - 1);
	ns_workers = MIN(NS_WORKERS, (ioq.depth - 1) / nr_ns);
	nr_slots = nr_ns * ns_workers;
	if ((mem = alloc_contig(nr_slots * NVME_PAGE, AC_ALIGN4K,
	    &phys)) == NULL)
		return ENOMEM;
	for (i = 0; i < nr_slots; i++) {
		slots[i].prp = (u64_t *)(mem + i * NVME_PAGE);
		slots[i].prp_phys = phys + i * NVME_PAGE;
	}
	return OK;
}

static int
sef_cb_init_fresh(int type, sef_init_info_t *UNUSED(info))
{
	long v = 0;
	int r;

	(void)env_parse("instance", "d", 0, &v, 0, 255);
	instance = (int)v;
	v = 0;
	(void)env_parse("disk_ro", "d", 0, &v, 0, 1);
	readonly = (int)v;
	v = 0;
	(void)env_parse("nvme_poll", "d", 0, &v, 0, 1);
	polling = (int)v;
	v = DEFAULT_TIMEOUT;
	(void)env_parse("nvme_timeout", "d", 0, &v, 100, 1000000);
	timeout_ticks = (clock_t)(v * sys_hz() / 1000);
	init_timer(&tick_timer);

	if ((r = probe(instance)) != OK) {
		printf("nvme%d: no such controller\n", instance);
		return r;
	}
	if ((r = setup()) != OK) {
		printf("nvme%d: not started (%d)\n", instance, r);
		return r;
	}
	blockdriver_announce(type);
	return OK;
}

static void
sef_cb_signal_handler(int signo)
{
	unsigned int i;

	if (signo != SIGTERM)
		return;

	/* A disk still in use means that the system is going down: stay until
	 * the last one is closed.
	 */
	terminating = 1;
	for (i = 0; i < nr_ns; i++)
		if (ns_tab[i].open_count > 0)
			return;
	controller_shutdown();
	exit(0);
}

int
main(int argc, char **argv)
{
	env_setargs(argc, argv);
	sef_setcb_init_fresh(sef_cb_init_fresh);
	sef_setcb_signal_handler(sef_cb_signal_handler);
	blockdriver_mt_support_lu();
	sef_startup();

	blockdriver_mt_task(&nvme_dtab);
	return 0;
}
