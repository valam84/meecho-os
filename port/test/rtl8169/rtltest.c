/*
 * The rtl8169 driver, its own file unchanged, against a model of the card.
 *
 * QEMU has no such card, and the laptop that has one (RTL8136, 10ec:8136)
 * is not at hand, so this is where the driver is run at all.  The model
 * knows what a driver can get wrong and a card will not mention: rings are
 * read from the address the card was given, only by a bus master; both start
 * at zero after a reset; an MSI is sent when a cause appears where there was
 * none; the station address is locked; and from the 8168G on the receiver
 * is behind a gate.  What it does not know is the chip's analogue side: a
 * driver that passes here has right rings and interrupts, not a right PHY.
 */
#include <minix/drivers.h>
#include <minix/netdriver.h>
#include <machine/pci.h>
#include <stdarg.h>
#include <sys/mman.h>

#define main driver_main
#include DRIVER
#undef main

static int verbose, checks, failures;
#define CHECK(c, ...) do {						\
	checks++;							\
	if (!(c)) { failures++; printf("FAIL %s: ", scene); }		\
	else if (verbose) printf("ok   %s: ", scene);			\
	if (!(c) || verbose) { printf(__VA_ARGS__); printf("\n"); }	\
} while (0)
static const char *scene = "";

/* ---- the card ---- */
static struct {
	u8_t r[256];
	u32_t hwver;
	int rxi, txi;		/* where the card is in its rings */
	int level, msi;		/* ISR & IMR stands; messages not yet taken */
	int enabled;		/* the kernel's side of the interrupt */
	u16_t pcicr;
	int with_window;	/* a memory BAR, and which */
	u16_t phy[32];
	int resets, raw_dma, locked_writes, gate_drops, port_io;
	int race;		/* a packet leaves as the causes are cleared */
	int link;
	int stuck;		/* sends nothing */
} hw;
#define R16(o) (*(u16_t *)&hw.r[o])
#define R32(o) (*(u32_t *)&hw.r[o])

static u8_t wire[4096][1600];	/* what the card sent */
static int wire_len[4096], wired;
static u8_t *arena;
static size_t arena_size;

static void level(void)
{
	int now = (R16(RL_ISR) & R16(RL_IMR)) != 0;

	if (now && !hw.level)
		hw.msi++;
	hw.level = now;
}

static re_desc *ring(int lo, int i)
{
	u64_t at = ((u64_t)R32(lo + 4) << 32) | R32(lo);

	if (!(hw.pcicr & PCI_CR_MAST_EN))
		return NULL;
	if (at < (u64_t)(uintptr_t)arena ||
	    at + (i + 1) * 16 > (u64_t)(uintptr_t)arena + arena_size) {
		hw.raw_dma++;
		return NULL;
	}
	return (re_desc *)(uintptr_t)at + i;
}

static void cause(int bits) { R16(RL_ISR) |= bits; level(); }

/* A packet arrives; flags are the descriptor's error bits. */
static int arrive(const u8_t *p, int len, u32_t flags)
{
	re_desc *d;

	if (!(hw.r[RL_CR] & RL_CR_RE) ||
	    !(R32(RL_RCR) & (RL_RCR_APM | RL_RCR_AB)))
		return 0;
	if (hw.hwver >= 0x4c000000 && (R32(RL_MISC) & RL_MISC_RXDV_GATED)) {
		hw.gate_drops++;
		return 0;
	}
	if ((d = ring(RL_RDSAR_LO, hw.rxi)) == NULL)
		return 0;
	if (!(d->status & DESC_OWN)) {
		cause(RL_ISR_RDU);
		return 0;
	}
	if ((int)(d->status & DESC_RX_LENMASK) < len + 4)
		return 0;
	memcpy((void *)(uintptr_t)d->addr_low, p, len);
	hw.rxi = (d->status & DESC_EOR) ? 0 : hw.rxi + 1;
	if (hw.rxi > N_RX_DESC)
		hw.raw_dma++;
	d->status = (d->status & DESC_EOR) | (flags & DESC_FS ? 0 :
	    DESC_FS | DESC_LS) | (flags & ~DESC_FS) | (len + 4);
	cause(RL_ISR_ROK);
	return 1;
}

static void transmit(void)
{
	re_desc *d;

	if (!(hw.r[RL_CR] & RL_CR_TE) || hw.stuck)
		return;
	while ((d = ring(RL_TNPDS_LO, hw.txi)) != NULL &&
	    (d->status & DESC_OWN)) {
		wire_len[wired % 4096] = d->status & 0xffff;
		memcpy(wire[wired % 4096], (void *)(uintptr_t)d->addr_low,
		    d->status & 0x7ff);
		wired++;
		hw.txi = (d->status & DESC_EOR) ? 0 : hw.txi + 1;
		d->status &= ~DESC_OWN;
		cause(RL_ISR_TOK);
	}
}

static u32_t reg_read(int o, int size)
{
	u32_t v = 0;

	memcpy(&v, &hw.r[o], size);
	return v;
}

static void reg_write(int o, int size, u32_t v)
{
	int i;

	if (o == RL_ISR) {
		if (hw.race) {
			hw.race = 0;
			transmit();
		}
		R16(RL_ISR) &= ~v;
		level();
		return;
	}
	if (o == RL_CR && (v & RL_CR_RST)) {
		hw.resets++;
		hw.r[RL_CR] = 0;
		R16(RL_IMR) = R16(RL_ISR) = 0;
		R32(RL_RCR) = 0;
		R32(RL_TCR) = hw.hwver;
		hw.rxi = hw.txi = 0;
		level();
		return;
	}
	if (o == RL_TCR) {
		R32(RL_TCR) = (v & ~0x7c800000) | hw.hwver;
		return;
	}
	if (o == RL_PHYAR) {
		i = (v >> 16) & 31;
		if (v & 0x80000000) {
			hw.phy[i] = i == 0 ? v & 0x7fff : v;	/* reset ends */
			R32(RL_PHYAR) = v & 0x7fffffff;
		} else
			R32(RL_PHYAR) = 0x80000000 | (v & 0x1f0000) |
			    hw.phy[i];
		return;
	}
	if (o < 6 && (hw.r[RL_9346CR] & 0xc0) != 0xc0) {
		hw.locked_writes++;
		return;
	}
	memcpy(&hw.r[o], &v, size);
	if (o == RL_CR && (v & (RL_CR_RE | RL_CR_TE))) {
		/* Looks at both rings at once: are the addresses ours? */
		if (v & RL_CR_RE)
			ring(RL_RDSAR_LO, 0);
		if (v & RL_CR_TE)
			ring(RL_TNPDS_LO, 0);
	}
	level();
}

static u8_t window[256];
u32_t model_read(const void *p, int s) { return reg_read((const u8_t *)p - window, s); }
void model_write(void *p, int s, u32_t v) { reg_write((u8_t *)p - window, s, v); }

#define IOBASE 0xc000
int sys_inb(port_t p, u32_t *v) { hw.port_io++; *v = reg_read(p - IOBASE, 1); return OK; }
int sys_inw(port_t p, u32_t *v) { hw.port_io++; *v = reg_read(p - IOBASE, 2); return OK; }
int sys_inl(port_t p, u32_t *v) { hw.port_io++; *v = reg_read(p - IOBASE, 4); return OK; }
int sys_outb(port_t p, u8_t v) { hw.port_io++; reg_write(p - IOBASE, 1, v); return OK; }
int sys_outw(port_t p, u16_t v) { hw.port_io++; reg_write(p - IOBASE, 2, v); return OK; }
int sys_outl(port_t p, u32_t v) { hw.port_io++; reg_write(p - IOBASE, 4, v); return OK; }

/* ---- the system ---- */
int sys_irqsetpolicy(int irq, int policy, int *hook) { return OK; }
int sys_irqenable(int *hook) { hw.enabled = 1; return OK; }
void micro_delay(int us) { }
unsigned sys_hz(void) { return 100; }
void env_setargs(int argc, char **argv) { }
int env_parse(const char *k, const char *f, int i, long *v, long lo, long hi) { return 0; }
void env_panic(const char *k) { panic("%s", k); }
void netdriver_task(const struct netdriver *t) { }
const char *netdriver_name(void) { return "rtl8169_0"; }
void panic(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	printf("PANIC %s: ", scene);
	if (fmt)
		vprintf(fmt, ap);
	printf("\n");
	exit(1);
}
void *alloc_contig(size_t size, int flags, phys_bytes *phys)
{
	arena = mmap(NULL, size, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
	arena_size = size;
	memset(arena, 0xa5, size);
	*phys = (phys_bytes)arena;
	return arena;
}
void *vm_map_phys(int who, void *phys, size_t size)
{
	return phys == (void *)0xfe000000UL ? window : MAP_FAILED;
}
void pci_init(void) { }
int pci_first_dev(int *d, u16_t *v, u16_t *i) { *d = 0; *v = 0x10ec; *i = 0x8136; return 1; }
int pci_next_dev(int *d, u16_t *v, u16_t *i) { return 0; }
void pci_reserve(int d) { }
int pci_get_bar64(int d, int port, u64_t *base, u32_t *size, int *io)
{
	if (!hw.with_window || port != PCI_BAR + 4 * hw.with_window)
		return -1;
	*base = 0xfe000000; *size = 4096; *io = 0;
	return OK;
}
u8_t pci_attr_r8(int d, int p) { return 33; }
u16_t pci_attr_r16(int d, int p) { return p == PCI_CR ? hw.pcicr : 0; }
u32_t pci_attr_r32(int d, int p) { return p == PCI_BAR ? IOBASE | 1 : 0; }
void pci_attr_w16(int d, int p, u16_t v) { if (p == PCI_CR) hw.pcicr = v; }

/* ---- the stack ---- */
static int slots = 1000;	/* receive buffers it has lent the driver */
static u8_t got[4096][1600];
static int got_len[4096], gots, ierr, links;
static u8_t cur[1600];
static int queued, sent;	/* packets it wants out; taken by the driver */

void netdriver_copyout(struct netdriver_data *d, size_t off, const void *p, size_t n) { memcpy(cur + off, p, n); }
static int pattern(int n) { return 60 + (n * 37) % 1455; }
void netdriver_copyin(struct netdriver_data *d, size_t off, void *p, size_t n)
{
	memset(p, sent & 0xff, n);
}
void netdriver_recv(void)
{
	ssize_t r;

	while (slots > 0 && (r = rl_table.ndr_recv(NULL, 1518)) != SUSPEND) {
		memcpy(got[gots % 4096], cur, r);
		got_len[gots++ % 4096] = r;
		slots--;
	}
}
void netdriver_send(void)
{
	while (queued > 0) {
		if (rl_table.ndr_send(NULL, pattern(sent)) == SUSPEND)
			break;
		sent++;
		queued--;
	}
}
void netdriver_link(void) { links++; }
void netdriver_stat_oerror(uint32_t n) { }
void netdriver_stat_coll(uint32_t n) { }
void netdriver_stat_ierror(uint32_t n) { ierr += n; }

/* Deliver the messages the kernel would: one notice for any number. */
static void run(void)
{
	int n = 0;

	while (hw.msi && hw.enabled && n++ < 1000) {
		hw.msi = 0;
		hw.enabled = 0;
		rl_table.ndr_intr(1);
	}
	CHECK(n < 1000, "interrupts end");
}

static void start(const char *name, u32_t hwver, int with_window)
{
	netdriver_addr_t a;
	uint32_t caps;
	unsigned ticks;
	static const u8_t mac[6] = { 0x02, 1, 2, 3, 4, 5 };

	scene = name;
	memset(&hw, 0, sizeof(hw));
	memset(hw.r, 0x5a, sizeof(hw.r));	/* what the last system left */
	memcpy(hw.r, mac, 6);
	hw.r[RL_CR] = hw.r[RL_9346CR] = 0;
	R32(RL_TCR) = hw.hwver = hwver;
	R32(RL_MISC) = 0x00080000;
	hw.with_window = with_window;
	hw.pcicr = 0;
	slots = 1000; gots = ierr = links = queued = sent = wired = 0;
	CHECK(rl_table.ndr_init(0, &a, &caps, &ticks) == OK, "init");
	CHECK(!memcmp(a.na_addr, mac, 6), "the station address is the card's");
	CHECK(hw.raw_dma == 0, "never pointed at memory not its own");
	CHECK((hw.port_io == 0) == (with_window != 0),
	    "registers through %s", with_window ? "the window" : "ports");
	rl_table.ndr_set_mode(NDEV_MODE_BCAST, NULL, 0);
	hw.r[RL_PHYSTAT] = RL_STAT_LINK | RL_STAT_100 | RL_STAT_FULLDUP;
}

static void traffic(void)
{
	u8_t p[1600];
	int i, bad = 0;

	/* Two and a half times round the ring, in bursts. */
	for (i = 0; i < 2600; i++) {
		memset(p, i & 0xff, sizeof(p));
		bad += !arrive(p, pattern(i), 0);
		slots = 1000;
		if (i % 7 == 6)
			run();
	}
	run();
	CHECK(bad == 0 && gots == 2600, "2600 packets in, %d came", gots);
	for (i = bad = 0; i < gots; i++)
		bad += got_len[i] != pattern(i) || got[i][0] != (i & 0xff) ||
		    got[i][got_len[i] - 1] != (i & 0xff);
	CHECK(bad == 0, "each whole and in order, %d not", bad);

	queued = 2600;
	netdriver_send();
	CHECK(sent == N_TX_DESC, "the ring takes %d, not %d", N_TX_DESC, sent);
	for (i = 0; i < 10; i++) {
		transmit();
		run();
	}
	CHECK(wired == 2600 && sent == 2600, "2600 packets out, %d went", wired);
	for (i = bad = 0; i < wired; i++)
		bad += wire_len[i] != pattern(i) || wire[i][0] != (i & 0xff);
	CHECK(bad == 0, "each whole and in order, %d not", bad);
}

int main(int argc, char **argv)
{
	u8_t p[1600];
	uint32_t media;
	int i, n;

	verbose = argc > 1;

	start("8105E, window in BAR 2", 0x40800000, 2);
	traffic();
	start("8106E", 0x44800000, 2);
	traffic();
	start("8106EUS, gated", 0x50800000, 2);
	traffic();
	CHECK(hw.gate_drops == 0, "the gate is open");
	start("8169SC, window in BAR 1", 0x18000000, 1);
	traffic();
	start("no window", 0x44800000, 0);
	traffic();

	start("race", 0x44800000, 2);
	memset(p, 1, sizeof(p));
	for (i = 0; i < 50; i++) {
		/* A second cause between the reading and the clearing. */
		queued = 1;
		netdriver_send();
		hw.race = 1;
		arrive(p, 60, 0);
		run();
	}
	CHECK(gots == 50 && wired == 50, "no cause is left standing: %d in, "
	    "%d out of 50", gots, wired);

	start("rubbish", 0x44800000, 2);
	arrive(p, 60, DESC_RX_RES | DESC_RX_CRC);
	arrive(p, 20, 0);
	arrive(p, 1500, DESC_FS);		/* a piece */
	arrive(p, 100, 0);
	run();
	CHECK(gots == 1 && got_len[0] == 100 && ierr == 3,
	    "three dropped and one kept: %d, %d errors", gots, ierr);
	start("nothing but rubbish", 0x44800000, 2);
	for (i = n = 0; i < 1500; i++) {
		n += arrive(p, 20, 0);
		run();
	}
	CHECK(n == 1500 && gots == 0, "the ring goes on, %d taken", n);

	start("the stack is slow", 0x44800000, 2);
	slots = 0;
	for (i = n = 0; i < 1100; i++) {
		memset(p, i & 0xff, sizeof(p));
		n += arrive(p, 60, 0);
		run();
	}
	CHECK(n == N_RX_DESC, "the ring filled, %d", n);
	slots = 3000;
	netdriver_recv();
	CHECK(gots == N_RX_DESC && got[1023][0] == 0xff, "all kept: %d", gots);
	n = arrive(p, 60, 0);
	run();
	CHECK(n && gots == N_RX_DESC + 1, "and it goes on");

	start("stuck", 0x44800000, 2);
	hw.stuck = 1;
	queued = 5;
	netdriver_send();
	arrive(p, 60, 0);
	n = hw.resets;
	for (i = 0; i < 3; i++)
		rl_table.ndr_tick();
	CHECK(hw.resets == n + 1, "reset once");
	hw.stuck = 0;
	run();
	gots = sent = wired = 0;
	hw.raw_dma = 0;
	slots = 1000;
	traffic();

	start("link", 0x44800000, 2);
	for (i = 0; i < 2; i++) {
		links = 0;
		hw.r[RL_PHYSTAT] = RL_STAT_LINK | RL_STAT_100 | RL_STAT_FULLDUP;
		cause(RL_ISR_PUN);
		run();
		CHECK(links == 1, "up is told");
		CHECK(rl_table.ndr_get_link(&media) == NDEV_LINK_UP &&
		    media == (IFM_ETHER | IFM_100_TX | IFM_FDX), "100, full");
		hw.r[RL_PHYSTAT] = 0;
		cause(RL_ISR_PUN);
		run();
		CHECK(links == 2, "down is told");
		CHECK(rl_table.ndr_get_link(&media) == NDEV_LINK_DOWN, "down");
	}

	start("another address", 0x44800000, 2);
	{
		netdriver_addr_t a = { { 2, 9, 8, 7, 6, 5 } };

		rl_table.ndr_set_hwaddr(&a);
		CHECK(!memcmp(hw.r, a.na_addr, 6) && hw.locked_writes == 0,
		    "the card has it");
	}
	start("gone", 0x44800000, 2);
	memset(hw.r, 0xff, sizeof(hw.r));
	rl_table.ndr_intr(1);
	CHECK(gots == 0 && links == 0, "a card that is gone is not listened to");

	printf("rtl8169: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
