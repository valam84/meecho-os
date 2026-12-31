/*
 * Memory a controller reads and writes, and the rings laid out in it: what
 * of the driver has no register in it.  Apart from xhci_ring.c because ohci
 * is built from this file too.
 */

#include <minix/drivers.h>
#include <minix/cachectl.h>
#include <minix/syslib.h>
#include <sys/mman.h>

#include <string.h>

#include "xhci.h"
#include "xhcireg.h"

/*
 * How much of a transfer is spent where.  Measured rather than reasoned
 * about: the first attempt to explain 648 KB/s produced three plausible
 * stories, and the way to choose between them is a counter.
 */
unsigned long xhci_t_cache, xhci_n_cache;
unsigned long xhci_t_poll, xhci_n_poll;
unsigned long xhci_t_setup, xhci_t_wire, xhci_n_wire;
unsigned long xhci_t_small, xhci_n_small;

unsigned long xhci_n_irq, xhci_n_alarm;

static unsigned long
elapsed(u64_t t)
{
	u64_t n;

	read_frclock_64(&n);
	return (unsigned long)frclock_64_to_micros(delta_frclock_64(t, n));
}

/*
 * Cache maintenance with the answer looked at, as in the GMAC driver and
 * for the reason written there: a call that quietly does nothing looks
 * exactly like a call that worked, and the symptom turns up layers away.
 */
void
xhci_cache(int op, void *addr, size_t len, const char *what)
{
	static int complained;
	u64_t t;
	int r;

	read_frclock_64(&t);
	xhci_n_cache++;

	if ((r = sys_cachectl(op, addr, len)) != OK && !complained) {
		log_warn(&xhci_log, "cache maintenance refused for %s: %d; "
		    "nothing below this will work\n", what, r);
		complained = 1;
	}

	xhci_t_cache += elapsed(t);
}

/*
 * One contiguous allocation per structure, page-aligned, which satisfies
 * every alignment and boundary rule the specification states at once: the
 * arrays and rings want 64-byte alignment and must not cross a 64 KiB
 * boundary, and a page-aligned 4 KiB page can do neither.  Saying it that
 * way is cheaper than four different alignments, and it is checked below
 * rather than asserted in a comment.
 */
void *
xhci_alloc_dma(size_t size, phys_bytes *phys, const char *what)
{
	void *v;

	/*
	 * A buffer of 64 KiB or more is aligned to 64 KiB, so that a transfer
	 * of up to 64 KiB is one TRB.  The chained descriptor is implemented
	 * and the stand checks it, but on the board a chained bulk read is
	 * followed, one time in a few dozen and only after the file system
	 * cache has been warmed on the same region, by a status block the
	 * storage driver does not recognise - and the mechanism has not
	 * been found.  Until it is, no transfer this driver is asked for
	 * crosses a 64 KiB boundary: the storage driver's chunk is 64 KiB
	 * and starts here.
	 */
	v = alloc_contig(size, size >= 0x10000 ? AC_ALIGN64K : AC_ALIGN4K,
	    phys);
	if (v == NULL) {
		log_warn(&xhci_log, "out of contiguous memory for %s\n", what);
		return NULL;
	}

	/*
	 * The controller cannot address above 4 GiB on this part, and it
	 * would not say so if it were handed such an address: the top half
	 * of the register is simply not there, and the transfer would land
	 * somewhere else entirely.
	 */
	if (!xhci.ac64 && (uint64_t)*phys + size > 0x100000000ULL) {
		log_warn(&xhci_log, "%s landed at 0x%lx, above the 4 GiB this "
		    "controller can address\n", what, (unsigned long)*phys);
		free_contig(v, size);
		return NULL;
	}

	memset(v, 0, size);
	return v;
}

/*
 * A ring: one page of entries, the last of which is a Link back to the
 * beginning with the toggle-cycle bit set.  That is how a fixed number of
 * entries becomes endless - the controller flips the cycle state it looks
 * for every time it follows the link, so an entry the driver has not
 * written yet never looks ready by accident.
 *
 * Command ring and transfer rings are the same shape and use the same
 * code, which is not tidiness: the wrap is where this driver's first real
 * defect was, and having one copy of it means it was fixed everywhere at
 * once.
 */
int
xhci_ring_setup(struct xhci_ring *r, const char *what)
{
	struct xhci_trb *link;
	void *v;

	if ((v = xhci_alloc_dma(XHCI_PAGE, &r->p, what)) == NULL)
		return ENOMEM;

	r->v = (vir_bytes)v;
	r->slots = XHCI_PAGE / XHCI_TRB_SIZE;
	r->enq = 0;
	r->cycle = 1;

	link = trb_at(r->v, r->slots - 1);
	link->p0 = (uint32_t)r->p;
	link->p1 = 0;
	link->status = 0;
	link->control = XHCI_TRB_TYPE(XHCI_TRB_LINK) | XHCI_TRB_TC;

	xhci_cache(CACHE_CLEAN, (void *)r->v, XHCI_PAGE, what);
	return OK;
}

/*
 * Put one entry on a ring.  Answers where it landed, because a completion
 * event names the entry it belongs to by address and that is how a caller
 * tells its own command from somebody else's.
 */
phys_bytes
xhci_ring_push(struct xhci_ring *r, uint32_t p0, uint32_t p1, uint32_t status,
	uint32_t control)
{
	struct xhci_trb *trb;
	phys_bytes where;

	/*
	 * The last entry is the Link, and wrapping means handing it over.
	 *
	 * This is where the first version of this code was wrong, and the
	 * way it was wrong is worth keeping: the Link was written once at
	 * initialisation with its cycle bit clear, and the driver only
	 * flipped its own cycle state.  But the Link is an entry like any
	 * other, and the controller reads its cycle bit to decide whether
	 * it is allowed to follow it.  Left clear while the controller
	 * looks for a set bit, the ring simply ends there: everything up to
	 * the Link works, and every command after the wrap gets no
	 * completion at all.  Which is exactly what the board reported -
	 * 255 commands through and the next 45 silent - and is why the
	 * wrap is tested on hardware rather than reasoned about.
	 *
	 * So the Link is given the cycle state the controller is looking
	 * for now, and only then does the driver flip its own.
	 */
	if (r->enq == r->slots - 1) {
		struct xhci_trb *link = trb_at(r->v, r->slots - 1);

		link->control = XHCI_TRB_TYPE(XHCI_TRB_LINK) | XHCI_TRB_TC |
		    (r->cycle ? XHCI_TRB_C : 0);
		xhci_cache(CACHE_CLEAN, link, XHCI_TRB_SIZE, "a link");

		r->enq = 0;
		r->cycle ^= 1;
	}

	trb = trb_at(r->v, r->enq);
	where = trb_phys(r->p, r->enq);

	trb->p0 = p0;
	trb->p1 = p1;
	trb->status = status;
	trb->control = control | (r->cycle ? XHCI_TRB_C : 0);

	xhci_cache(CACHE_CLEAN, trb, XHCI_TRB_SIZE, "a ring entry");

	r->enq++;
	return where;
}

void
xhci_ring_free(struct xhci_ring *r)
{
	if (r->v != 0) {
		free_contig((void *)r->v, XHCI_PAGE);
		r->v = 0;
	}
}
