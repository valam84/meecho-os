/*
 * An OHCI in the shape of an xHCI: the functions xhci_dev.c, xhci_tree.c and
 * xhci_urb.c call in xhci_ring.c, for a controller that has no slots, no
 * contexts, no command ring and no event ring.
 *
 * What there is instead is an endpoint descriptor (ED) for every endpoint,
 * on one of three lists, and a queue of transfer descriptors (TD) on each.
 * A finished TD is taken off its queue and put on a "done list", which the
 * controller writes to memory at the end of a frame.  So:
 *
 *   a command		is carried out here, at once, by editing EDs
 *   a doorbell		reads the TRBs waiting on the ring and makes TDs of
 *			them
 *   an event		is made up when the last TD of a transfer is done
 *
 * The memory is a PC's: this file is built for nothing else, DMA there is
 * coherent, and there is no cache maintenance in it.
 */

#include <minix/drivers.h>
#include <minix/syslib.h>

#include <stdlib.h>
#include <string.h>

#include "ohci.h"

/* The descriptors, as the controller reads them. */
struct ed {
	volatile uint32_t ctl;
	volatile uint32_t tail;
	volatile uint32_t head;
	volatile uint32_t next;
};
#define ED_FA(a)	(a)
#define ED_FA_MASK	0x7fu
#define ED_EN(n)	((n) << 7)
#define ED_LOW		(1u << 13)
#define ED_SKIP		(1u << 14)
#define ED_MPS(n)	((uint32_t)(n) << 16)
#define ED_MPS_MASK	(0x7ffu << 16)
#define ED_HALTED	1u		/* in head */
#define ED_CARRY	2u		/* in head: the data toggle */
#define ED_PTR(h)	((h) & ~0xfu)

struct td {
	volatile uint32_t ctl;
	volatile uint32_t cbp;
	volatile uint32_t next;
	volatile uint32_t be;
};
#define TD_ROUND	(1u << 18)	/* a short packet is no error */
#define TD_SETUP	(0u << 19)
#define TD_OUT		(1u << 19)
#define TD_IN		(2u << 19)
#define TD_QUIET	(7u << 21)	/* no interrupt for this one */
#define TD_DATA0	(2u << 24)
#define TD_DATA1	(3u << 24)
#define TD_CC(c)	((c) >> 28)
#define TD_CC_NEW	(0xfu << 28)

#define CC_STALL	4
#define CC_OVERRUN	8		/* more than was asked for: babble */
#define CC_UNDERRUN	9		/* less */

struct hcca {
	volatile uint32_t table[32];
	volatile uint16_t frame;
	uint16_t pad;
	volatile uint32_t done;
	uint8_t reserved[120];
};

#define NTDS		512
#define NEDS		256
#define TD_BYTES	4096		/* in one TD; two pages at most */
#define NLEVELS		6		/* every 1, 2, 4 ... 32 ms */
#define NSKEL		(63 + 2)	/* the tree, control, bulk */
#define SKEL_CONTROL	63
#define SKEL_BULK	64

struct ohci_hc ohci_hc[OHCI_MAX_HCS];
unsigned ohci_nhcs;

static struct td *tds;
static phys_bytes tds_phys;
static struct ed *eds;
static phys_bytes eds_phys;

struct oep;

/* A transfer: what one doorbell was rung for, until its last TD is done. */
struct xfer {
	struct xfer *next;		/* on the same endpoint; or free */
	unsigned ntrbs;
	phys_bytes trb[XHCI_TD_MAX_TRBS];
	unsigned len[XHCI_TD_MAX_TRBS];
	unsigned got[XHCI_TD_MAX_TRBS];
	int control;
	unsigned last;			/* its last TD */
};

/* An endpoint. */
struct oep {
	unsigned slot, dci, type;
	struct ohci_hc *hc;
	unsigned ed;
	unsigned skel;			/* the fixed ED it hangs behind */
	unsigned level;
	struct xhci_ring ring;		/* a copy: where to read TRBs */
	unsigned deq, cycle;
	unsigned tail;			/* the empty TD at the end */
	int stalled;			/* the device halted it, not the wire */
	struct xfer *first;
};

static struct oep *slot_ep[OHCI_MAX_SLOTS + 1][32];
static unsigned char slot_used[OHCI_MAX_SLOTS + 1];
static uint64_t slot_ctx[OHCI_MAX_SLOTS + 1];	/* written, never read */

/* What the driver knows about a TD; "x" is NULL for one nobody waits for. */
static struct {
	struct oep *ep;
	struct xfer *x;
	unsigned trb;
	unsigned len;
	unsigned next;			/* free list */
} td_sw[NTDS];
static unsigned td_free, ntd_free;	/* NTDS ends the list */
static unsigned char ed_used[NEDS];

#define NXFERS		64
static struct xfer xfers[NXFERS], *xfer_free;

#define NEVENTS		256
static struct xhci_trb evq[NEVENTS];
static unsigned ev_head, ev_count;

static uint32_t
rd(const struct ohci_hc *hc, unsigned reg)
{
	return xhci_rd(hc->regs, reg);
}

static void
wr(const struct ohci_hc *hc, unsigned reg, uint32_t v)
{
	xhci_wr(hc->regs, reg, v);
}

static uint32_t
td_phys(unsigned i)
{
	return (uint32_t)(tds_phys + i * sizeof(struct td));
}

static unsigned
td_index(uint32_t phys)
{
	return (unsigned)((ED_PTR(phys) - (uint32_t)tds_phys) /
	    sizeof(struct td));
}

static struct hcca *
hcca(const struct ohci_hc *hc)
{
	return (struct hcca *)hc->page;
}

static struct ed *
skel(const struct ohci_hc *hc, unsigned i)
{
	return (struct ed *)(hc->page + sizeof(struct hcca)) + i;
}

static uint32_t
skel_phys(const struct ohci_hc *hc, unsigned i)
{
	return (uint32_t)(hc->page_phys + sizeof(struct hcca) +
	    i * sizeof(struct ed));
}

/*===========================================================================*
 *    descriptors                                                            *
 *===========================================================================*/
static unsigned
td_get(void)
{
	unsigned i = td_free;

	/* The callers have counted; see doorbell. */
	td_free = td_sw[i].next;
	ntd_free--;
	memset((void *)&tds[i], 0, sizeof(tds[i]));
	td_sw[i].ep = NULL;
	td_sw[i].x = NULL;
	return i;
}

static void
td_put(unsigned i)
{
	td_sw[i].x = NULL;
	td_sw[i].ep = NULL;
	td_sw[i].next = td_free;
	td_free = i;
	ntd_free++;
}

static void
event(const struct oep *ep, phys_bytes trb, unsigned cc, unsigned residue)
{
	struct xhci_trb *ev;

	if (ev_count == NEVENTS) {
		log_warn(&xhci_log, "too many events; one is lost\n");
		return;
	}
	ev = &evq[(ev_head + ev_count++) % NEVENTS];
	ev->p0 = (uint32_t)trb;
	ev->p1 = 0;
	ev->status = cc << 24 | residue;
	ev->control = XHCI_TRB_TYPE(XHCI_TRB_TRANSFER_EVENT) |
	    XHCI_TRB_SLOT_ID(ep->slot) | XHCI_TRB_EP_ID(ep->dci);
}

/*
 * A transfer is over: its events.  A short answer is reported on the TRB it
 * fell short in, and then the end of the whole on the last one, as an xHCI
 * does it - but both at once, so that nobody finds the second one later and
 * takes it for the end of the next transfer.
 */
static void
xfer_done(struct oep *ep, struct xfer *x, unsigned trb, unsigned cc)
{
	struct xfer **p;
	unsigned i, last = x->ntrbs - 1;

	for (p = &ep->first; *p != NULL; p = &(*p)->next)
		if (*p == x) {
			*p = x->next;
			break;
		}

	if (cc != XHCI_CC_SUCCESS)
		event(ep, x->trb[trb], cc, x->len[trb] - x->got[trb]);
	else {
		for (i = 0; i <= last; i++)
			if (x->got[i] < x->len[i])
				break;
		if (i <= last)
			event(ep, x->trb[i], XHCI_CC_SHORT_PACKET,
			    x->len[i] - x->got[i]);
		if (i != last)
			event(ep, x->trb[last], XHCI_CC_SUCCESS,
			    i < last ? x->len[last] : 0);
	}

	x->next = xfer_free;
	xfer_free = x;
}

/* Tell the controller there is something on a list it may think is empty. */
static void
poke(const struct oep *ep)
{
	if (ep->skel == SKEL_CONTROL)
		wr(ep->hc, OHCI_CMDSTATUS, CMD_CLF);
	else if (ep->skel == SKEL_BULK)
		wr(ep->hc, OHCI_CMDSTATUS, CMD_BLF);
}

/*
 * One finished TD.  An error stops its endpoint, and then the queue is the
 * driver's to edit: what is left of the transfer goes.  A short packet in
 * the middle of one stops it too, and is no error; the endpoint goes on,
 * with the status stage if there is one.
 */
static void
td_done(unsigned i)
{
	struct oep *ep = td_sw[i].ep;
	struct xfer *x = td_sw[i].x;
	struct ed *ed;
	unsigned cc, trb, left, next, stop;

	if (x == NULL) {		/* its endpoint has gone since */
		td_put(i);
		return;
	}

	ed = &eds[ep->ed];
	cc = TD_CC(tds[i].ctl);
	trb = td_sw[i].trb;
	left = tds[i].cbp != 0 ? tds[i].be - tds[i].cbp + 1 : 0;
	if (left > td_sw[i].len)
		left = td_sw[i].len;
	if (cc == 0 || cc == CC_UNDERRUN)
		x->got[trb] += td_sw[i].len - left;

	if (cc == 0) {
		if (i == x->last)
			xfer_done(ep, x, trb, XHCI_CC_SUCCESS);
		td_put(i);
		return;
	}

	/* Off with the rest of it, up to the status stage or to the end. */
	next = td_index(ed->head);
	if (i != x->last) {
		for (;;) {
			stop = next;
			if (cc == CC_UNDERRUN && x->control && stop == x->last)
				break;
			next = td_index(tds[stop].next);
			td_put(stop);
			if (stop == x->last)
				break;
		}
	}

	if (cc == CC_UNDERRUN) {
		ed->head = td_phys(next) | (ed->head & ED_CARRY);
		poke(ep);
		if (!x->control || i == x->last)
			xfer_done(ep, x, trb, XHCI_CC_SUCCESS);
	} else {
		ed->head = td_phys(next) | (ed->head & ED_CARRY) | ED_HALTED;
		log_debug(&xhci_log, "slot %u endpoint %u: condition %u\n",
		    ep->slot, ep->dci, cc);
		ep->stalled = cc == CC_STALL;
		xfer_done(ep, x, trb, cc == CC_STALL ? XHCI_CC_STALL :
		    cc == CC_OVERRUN ? XHCI_CC_BABBLE : XHCI_CC_TRANSACTION);
	}
	td_put(i);
}

/*
 * What a controller has to say.  The done list is newest first, and the
 * controller does not write another until it is told this one was taken.
 */
void
ohci_hc_poll(struct ohci_hc *hc)
{
	static unsigned order[NTDS];
	uint32_t st, v, p;
	unsigned n, i;

	st = rd(hc, OHCI_INTSTATUS);
	if (st == 0xffffffff)
		return;

	if (st & INT_WDH) {
		p = ED_PTR(hcca(hc)->done);
		hcca(hc)->done = 0;
		wr(hc, OHCI_INTSTATUS, INT_WDH);
		for (n = 0; p != 0 && n < NTDS; n++) {
			i = td_index(p);
			if (i >= NTDS) {
				log_warn(&xhci_log, "%s: a done list that "
				    "leads to 0x%x\n", hc->name, p);
				break;
			}
			order[n] = i;
			p = ED_PTR(tds[i].next);
		}
		while (n > 0)
			td_done(order[--n]);
	}

	if (st & INT_RHSC) {
		wr(hc, OHCI_INTSTATUS, INT_RHSC);
		for (i = 0; i < hc->nports; i++) {
			v = rd(hc, OHCI_RHPORT(i));
			if (v & PORT_CSC)
				xhci.port_news |= 1u << (hc->first_port + i);
			/*
			 * The rest is not news, and is cleared here: on some
			 * controllers the line stays up while a bit stands.
			 */
			v &= PORT_PESC | PORT_PSSC | PORT_OCIC;
			if (v != 0)
				wr(hc, OHCI_RHPORT(i), v);
		}
	}

	if (st & INT_UE) {
		log_warn(&xhci_log, "%s: the controller stopped on an error of "
		    "its own\n", hc->name);
		wr(hc, OHCI_INTDISABLE, INT_UE);
		wr(hc, OHCI_INTSTATUS, INT_UE);
	}
	if (st & INT_SF)
		wr(hc, OHCI_INTSTATUS, INT_SF);
}

/* Two frames from now, no list is where it was. */
static void
two_frames(const struct ohci_hc *hc)
{
	uint32_t start = rd(hc, OHCI_FMNUMBER);
	unsigned spins;

	for (spins = 0; spins < 100; spins++) {
		if (((rd(hc, OHCI_FMNUMBER) - start) & 0xffff) >= 2)
			return;
		micro_delay(100);
	}
}

/*===========================================================================*
 *    endpoints                                                              *
 *===========================================================================*/
static struct xhci_device *
device_in(unsigned slot)
{
	unsigned i;

	for (i = 0; slot != 0 && i < XHCI_MAX_DEVS; i++)
		if (xhci.dev[i].slot == slot)
			return &xhci.dev[i];
	return NULL;
}

static struct ohci_hc *
hc_of(unsigned port)
{
	unsigned i;

	for (i = 0; i < ohci_nhcs; i++)
		if (port >= ohci_hc[i].first_port &&
		    port < ohci_hc[i].first_port + ohci_hc[i].nports)
			return &ohci_hc[i];
	return NULL;
}

/* An endpoint as its context describes it, onto a list. */
static int
ep_add(struct xhci_device *dev, unsigned dci, const uint32_t *ctx,
	unsigned addr)
{
	struct xhci_ring *ring = NULL;
	struct ohci_hc *hc = hc_of(dev->port);
	struct oep *ep;
	struct ed *ed, *s;
	unsigned i, best, n;

	if (dci == 1)
		ring = &dev->ep0;
	for (i = 0; i < dev->neps; i++)
		if (dev->ep[i].dci == dci)
			ring = &dev->ep[i].ring;
	if (ring == NULL || hc == NULL || dci >= 32)
		return EINVAL;

	for (i = 0; i < NEDS && ed_used[i]; i++)
		;
	if (i == NEDS || ntd_free == 0 || (ep = calloc(1, sizeof(*ep))) == NULL)
		return ENOMEM;
	ed_used[i] = 1;

	ep->slot = dev->slot;
	ep->dci = dci;
	ep->hc = hc;
	ep->ed = i;
	ep->ring = *ring;
	ep->type = (ctx[1] >> 3) & 7;
	ep->deq = (unsigned)(((ctx[2] & ~0xfu) - (uint32_t)ring->p) /
	    XHCI_TRB_SIZE);
	ep->cycle = ctx[2] & XHCI_EP_DCS;
	ep->tail = td_get();

	if (ep->type == XHCI_EP_TYPE_CONTROL)
		ep->skel = SKEL_CONTROL;
	else if (ep->type == XHCI_EP_TYPE_BULK_IN ||
	    ep->type == XHCI_EP_TYPE_BULK_OUT)
		ep->skel = SKEL_BULK;
	else {
		/* The context counts 2^n times 125 us; the tree, 2^n ms. */
		n = (ctx[0] >> 16) & 0xff;
		n = n < 3 ? 0 : n - 3;
		ep->level = n = n >= NLEVELS ? NLEVELS - 1 : n;
		for (best = 0, i = 1; i < (1u << n); i++)
			if (hc->load[i] < hc->load[best])
				best = i;
		for (i = best; i < 32; i += 1u << n)
			hc->load[i]++;
		ep->skel = (1u << n) - 1 + best;
	}

	ed = &eds[ep->ed];
	ed->ctl = ED_FA(addr) | ED_EN(dci / 2) |
	    (dev->speed == 2 ? ED_LOW : 0) | ED_MPS((ctx[1] >> 16) & 0x7ff);
	ed->tail = ed->head = td_phys(ep->tail);
	s = skel(hc, ep->skel);
	ed->next = s->next;
	s->next = (uint32_t)(eds_phys + ep->ed * sizeof(struct ed));

	slot_ep[dev->slot][dci] = ep;
	return OK;
}

/*
 * And off it.  The controller may be looking at the ED, or be about to: it
 * is told to skip it, the control and bulk lists are stopped - it keeps its
 * place in those in a register - and two frames later it is nobody's.
 *
 * TDs already done but not yet reported are still the controller's; they
 * are marked as nobody's and come back with a later done list.
 */
static void
ep_del(struct oep *ep)
{
	struct ohci_hc *hc = ep->hc;
	struct ed *ed = &eds[ep->ed], *p;
	uint32_t self = (uint32_t)(eds_phys + ep->ed * sizeof(struct ed));
	uint32_t ctl = rd(hc, OHCI_CONTROL);
	struct xfer *x;
	unsigned i, next;

	ed->ctl |= ED_SKIP;
	if (ep->skel == SKEL_CONTROL)
		wr(hc, OHCI_CONTROL, ctl & ~CTL_CLE);
	else if (ep->skel == SKEL_BULK)
		wr(hc, OHCI_CONTROL, ctl & ~CTL_BLE);
	two_frames(hc);

	for (p = skel(hc, ep->skel); p->next != self;
	    p = &eds[(p->next - (uint32_t)eds_phys) / sizeof(struct ed)])
		;
	p->next = ed->next;
	if (ep->skel == SKEL_CONTROL)
		wr(hc, OHCI_CONTROL_CUR, 0);
	else if (ep->skel == SKEL_BULK)
		wr(hc, OHCI_BULK_CUR, 0);
	else {
		i = ep->skel - ((1u << ep->level) - 1);
		for (; i < 32; i += 1u << ep->level)
			hc->load[i]--;
		two_frames(hc);		/* it may still hold this pointer */
	}
	wr(hc, OHCI_CONTROL, ctl);
	poke(ep);

	for (i = 0; i < NTDS; i++)
		if (td_sw[i].ep == ep) {
			td_sw[i].ep = NULL;
			td_sw[i].x = NULL;
		}
	for (i = td_index(ed->head); i != ep->tail; i = next) {
		next = td_index(tds[i].next);
		td_put(i);
	}
	td_put(ep->tail);
	while ((x = ep->first) != NULL) {
		ep->first = x->next;
		x->next = xfer_free;
		xfer_free = x;
	}

	ed_used[ep->ed] = 0;
	slot_ep[ep->slot][ep->dci] = NULL;
	free(ep);
}

/*===========================================================================*
 *    what xhci_ring.c is asked for                                          *
 *===========================================================================*/
/* The next TRB the driver has put on the ring, or NULL. */
static struct xhci_trb *
next_trb(struct oep *ep, phys_bytes *phys)
{
	struct xhci_trb *t;

	for (;;) {
		t = trb_at(ep->ring.v, ep->deq);
		if ((t->control & XHCI_TRB_C) != ep->cycle)
			return NULL;
		if (XHCI_TRB_TYPE_OF(t->control) != XHCI_TRB_LINK)
			break;
		ep->deq = 0;
		ep->cycle ^= 1;
	}
	*phys = trb_phys(ep->ring.p, ep->deq);
	ep->deq++;
	return t;
}

/* One more TD at the end of the queue: the empty one there is filled in. */
static void
td_add(struct oep *ep, struct xfer *x, unsigned trb, uint32_t ctl,
	uint32_t phys, unsigned len)
{
	unsigned i = ep->tail, tail = td_get();

	tds[i].ctl = ctl | TD_QUIET | TD_CC_NEW;
	tds[i].cbp = len != 0 ? phys : 0;
	tds[i].be = len != 0 ? phys + len - 1 : 0;
	tds[i].next = td_phys(tail);
	td_sw[i].ep = ep;
	td_sw[i].x = x;
	td_sw[i].trb = trb;
	td_sw[i].len = len;
	x->last = i;
	ep->tail = tail;
}

void
xhci_doorbell(struct xhci_device *dev, unsigned target)
{
	struct oep *ep = dev->slot != 0 ? slot_ep[dev->slot][target] : NULL;
	struct xhci_trb *t[XHCI_TD_MAX_TRBS];
	struct xfer *x;
	phys_bytes phys;
	uint32_t ctl;
	unsigned i, n, need, len, off, chunk;

	if (ep == NULL) {
		log_warn(&xhci_log, "slot %u has no endpoint %u\n", dev->slot,
		    target);
		return;
	}

	while ((t[0] = next_trb(ep, &phys)) != NULL) {
		if ((x = xfer_free) == NULL) {
			event(ep, phys, XHCI_CC_TRB_ERROR, 0);
			continue;
		}

		/* The TRBs of one transfer: the last one asks for an event. */
		x->ntrbs = 0;
		x->control = ep->dci == 1;
		need = 0;
		for (n = 0;;) {
			x->trb[n] = phys;
			x->len[n] = x->got[n] = 0;
			switch (XHCI_TRB_TYPE_OF(t[n]->control)) {
			case XHCI_TRB_DATA:
			case XHCI_TRB_NORMAL:
				x->len[n] = t[n]->status & 0x1ffff;
			}
			need += x->len[n] / TD_BYTES + 1;
			n++;
			if ((t[n - 1]->control & XHCI_TRB_IOC) ||
			    n == XHCI_TD_MAX_TRBS ||
			    (t[n] = next_trb(ep, &phys)) == NULL)
				break;
		}
		x->ntrbs = n;
		if (need > ntd_free) {
			log_warn(&xhci_log, "no room for a transfer in %u "
			    "parts\n", need);
			event(ep, x->trb[n - 1], XHCI_CC_TRB_ERROR, 0);
			continue;
		}
		xfer_free = x->next;

		for (i = 0; i < n; i++) {
			switch (XHCI_TRB_TYPE_OF(t[i]->control)) {
			case XHCI_TRB_SETUP:
				/* Its eight bytes are in the TRB itself. */
				td_add(ep, x, i, TD_SETUP | TD_DATA0,
				    (uint32_t)x->trb[i], 8);
				td_sw[x->last].len = 0;
				continue;
			case XHCI_TRB_STATUS:
				td_add(ep, x, i, TD_DATA1 |
				    ((t[i]->control & XHCI_TRB_DIR_IN) ?
				    TD_IN : TD_OUT), 0, 0);
				continue;
			case XHCI_TRB_DATA:
				ctl = TD_DATA1 |
				    ((t[i]->control & XHCI_TRB_DIR_IN) ?
				    TD_IN : TD_OUT);
				break;
			default:
				ctl = (ep->dci & 1) ? TD_IN : TD_OUT;
				break;
			}

			/*
			 * Pieces of a page's size: two pages is as far as a
			 * TD reaches, and it is a whole number of packets of
			 * any size there is below high speed.
			 */
			len = x->len[i];
			off = 0;
			do {
				chunk = MIN(len - off, TD_BYTES);
				td_add(ep, x, i, ctl | (off + chunk == len &&
				    (i == n - 1 || x->control) ? TD_ROUND : 0),
				    t[i]->p0 + off, chunk);
				ctl &= ~TD_DATA1;	/* then by itself */
				off += chunk;
			} while (off < len);
		}
		tds[x->last].ctl &= ~TD_QUIET;

		x->next = NULL;
		{
			struct xfer **p = &ep->first;

			while (*p != NULL)
				p = &(*p)->next;
			*p = x;
		}
		eds[ep->ed].tail = td_phys(ep->tail);	/* over to it */
	}
	poke(ep);
}

/* What the controller is told of a device, copied where it would keep it. */
static void
context_out(struct xhci_device *dev, unsigned ctx, unsigned words)
{
	memcpy((void *)(dev->dev_ctx + ctx * xhci.context_size),
	    (void *)(dev->in_ctx + (ctx + 1) * xhci.context_size),
	    words * sizeof(uint32_t));
}

static const uint32_t *
context_in(const struct xhci_device *dev, unsigned ctx)
{
	return (const uint32_t *)(dev->in_ctx + (ctx + 1) * xhci.context_size);
}

static int
address_device(struct xhci_device *dev)
{
	int r;

	if ((r = ep_add(dev, 1, context_in(dev, 1), 0)) != OK)
		return r;
	context_out(dev, 0, 3);
	context_out(dev, 1, 5);

	/* An xHCI says this by itself.  The address is the slot's number. */
	if ((r = xhci_control(dev, 0, 5 /* SET_ADDRESS */, dev->slot, 0, 0,
	    NULL)) != OK)
		return r;
	eds[slot_ep[dev->slot][1]->ed].ctl |= ED_FA(dev->slot);
	return OK;
}

static int
configure_ep(struct xhci_device *dev)
{
	const uint32_t *in = (const uint32_t *)dev->in_ctx;
	unsigned dci;
	int r;

	for (dci = 2; dci < 32; dci++)
		if ((in[0] & (1u << dci)) && slot_ep[dev->slot][dci] != NULL)
			ep_del(slot_ep[dev->slot][dci]);
	for (dci = 2; dci < 32; dci++)
		if ((in[1] & (1u << dci)) && (r = ep_add(dev, dci,
		    context_in(dev, dci), dev->slot)) != OK)
			return r;
	context_out(dev, 0, 3);
	return OK;
}

int
xhci_cmd(uint32_t p0, uint32_t p1, uint32_t status, uint32_t control,
	struct xhci_trb *ev)
{
	unsigned slot = XHCI_EVENT_SLOT_ID(control);
	unsigned dci = XHCI_EVENT_EP_ID(control), i;
	unsigned type = XHCI_TRB_TYPE_OF(control);
	struct xhci_device *dev = device_in(slot);
	struct oep *ep = NULL;
	struct ed *ed;
	int r = OK;

	(void)p1;
	(void)status;

	if (type != XHCI_TRB_ENABLE_SLOT) {
		if (dev == NULL || slot > OHCI_MAX_SLOTS)
			return EINVAL;
		ep = slot_ep[slot][dci];
	}

	switch (type) {
	case XHCI_TRB_ENABLE_SLOT:
		for (slot = 1; slot <= OHCI_MAX_SLOTS && slot_used[slot];
		    slot++)
			;
		if (slot > OHCI_MAX_SLOTS)
			return EIO;
		slot_used[slot] = 1;
		break;
	case XHCI_TRB_DISABLE_SLOT:
		for (i = 1; i < 32; i++)
			if (slot_ep[slot][i] != NULL)
				ep_del(slot_ep[slot][i]);
		slot_used[slot] = 0;
		break;
	case XHCI_TRB_ADDRESS_DEVICE:
		r = address_device(dev);
		break;
	case XHCI_TRB_CONFIGURE_EP:
		r = configure_ep(dev);
		break;
	case XHCI_TRB_EVALUATE_CTX:
		/* The control endpoint's packet size, and it is idle. */
		ed = &eds[slot_ep[slot][1]->ed];
		ed->ctl = (ed->ctl & ~ED_MPS_MASK) |
		    (context_in(dev, 1)[1] & ED_MPS_MASK);
		context_out(dev, 1, 5);
		break;
	case XHCI_TRB_RESET_EP:
		/*
		 * Halted, so it is the driver's to write.  A stall is cleared
		 * on the device too, and its data toggle starts anew; a
		 * packet lost on the wire moved neither side's.
		 */
		if (ep == NULL)
			return EINVAL;
		eds[ep->ed].head &= ~(ED_HALTED |
		    (ep->stalled ? ED_CARRY : 0));
		break;
	case XHCI_TRB_SET_TR_DEQ:
		if (ep == NULL)
			return EINVAL;
		ep->deq = (unsigned)(((p0 & ~0xfu) - (uint32_t)ep->ring.p) /
		    XHCI_TRB_SIZE);
		ep->cycle = p0 & XHCI_EP_DCS;
		break;
	default:
		return EINVAL;
	}

	if (ev != NULL) {
		memset(ev, 0, sizeof(*ev));
		ev->status = XHCI_CC_SUCCESS << 24;
		ev->control = XHCI_TRB_TYPE(XHCI_TRB_CMD_COMPLETION) |
		    XHCI_TRB_SLOT_ID(slot);
	}
	return r;
}

/*
 * Waiting here is looking again every tenth of a millisecond.  Only
 * enumeration waits; the clients' transfers are told of by interrupt.
 */
int
xhci_events_drain(unsigned usec, struct xhci_trb *want, unsigned want_type)
{
	struct xhci_trb ev;
	unsigned waited, i;
	int seen = 0, got = 0;

	for (waited = 0;; waited += 100) {
		for (i = 0; i < ohci_nhcs; i++)
			ohci_hc_poll(&ohci_hc[i]);

		while (ev_count > 0) {
			ev = evq[ev_head];
			ev_head = (ev_head + 1) % NEVENTS;
			ev_count--;
			seen++;
			if (xhci_urb_transfer_event(&ev))
				continue;
			if (want != NULL && !got &&
			    want_type == XHCI_TRB_TRANSFER_EVENT) {
				*want = ev;
				got = 1;
			}
		}
		if (got || waited >= usec)
			return seen;
		micro_delay(100);
	}
}

/* A root port in an xHCI's words. */
uint32_t
xhci_portsc(unsigned port)
{
	struct ohci_hc *hc = hc_of(port);
	uint32_t v, r = 0;

	if (hc == NULL)
		return 0;
	v = rd(hc, OHCI_RHPORT(port - hc->first_port));
	if (v & PORT_CCS)
		r |= XHCI_PORTSC_CCS | (v & PORT_LSDA ? 2 : 1) << 10;
	if (v & PORT_PES)
		r |= XHCI_PORTSC_PED;
	if (v & PORT_PRS)
		r |= XHCI_PORTSC_PR;
	if (v & PORT_PPS)
		r |= XHCI_PORTSC_PP;
	if (v & PORT_CSC)
		r |= XHCI_PORTSC_CSC;
	return r;
}

/* Only "seen that" is ever written: the connection's change bit. */
void
xhci_portsc_set(unsigned port, uint32_t v)
{
	struct ohci_hc *hc = hc_of(port);

	if (hc != NULL && (v & XHCI_PORTSC_CSC))
		wr(hc, OHCI_RHPORT(port - hc->first_port), PORT_CSC);
}

/*
 * A controller holds a port in reset for ten milliseconds, and a device on
 * a root port is owed fifty (USB 2.0, 7.1.7.5, TDRSTR): five in a row, as
 * Linux does it.
 */
int
xhci_port_reset(unsigned port)
{
	struct ohci_hc *hc = hc_of(port);
	unsigned reg, n, spins;
	uint32_t v = 0;

	if (hc == NULL)
		return ENODEV;
	reg = OHCI_RHPORT(port - hc->first_port);

	for (n = 0; n < 5; n++) {
		if (!(rd(hc, reg) & PORT_CCS))
			return ENODEV;
		wr(hc, reg, PORT_PRS);
		for (spins = 0; spins < 500; spins++) {
			micro_delay(100);
			if ((v = rd(hc, reg)) & PORT_PRSC)
				break;
		}
		wr(hc, reg, PORT_PRSC);
	}
	micro_delay(50000);		/* and its time to recover */

	v = rd(hc, reg);
	if (!(v & PORT_PES)) {
		log_warn(&xhci_log, "port %u did not enable: 0x%08x\n",
		    port + 1, v);
		return EIO;
	}
	wr(hc, reg, PORT_PESC | PORT_CSC);
	log_info(&xhci_log, "port %u after reset: 0x%08x, %s speed\n",
	    port + 1, v, v & PORT_LSDA ? "low" : "full");
	return OK;
}

void
xhci_say_state(void)
{
	struct ohci_hc *hc;

	for (hc = ohci_hc; hc < &ohci_hc[ohci_nhcs]; hc++)
		log_warn(&xhci_log, "%s: control 0x%x, status 0x%x of 0x%x, "
		    "frame %u, done 0x%x; %lu interrupt(s)\n", hc->name,
		    rd(hc, OHCI_CONTROL), rd(hc, OHCI_INTSTATUS),
		    rd(hc, OHCI_INTENABLE), rd(hc, OHCI_FMNUMBER),
		    hcca(hc)->done, xhci_n_irq);
}

/*===========================================================================*
 *    the controllers                                                        *
 *===========================================================================*/
int
ohci_hc_init(void)
{
	unsigned i;

	/* The registers and descriptors hold 32 bits of an address. */
	xhci.ac64 = 0;
	xhci.context_size = 32;
	xhci.nslots = OHCI_MAX_SLOTS;
	xhci.dcbaa = (vir_bytes)slot_ctx;

	if ((tds = xhci_alloc_dma(NTDS * sizeof(*tds), &tds_phys,
	    "the transfer descriptors")) == NULL ||
	    (eds = xhci_alloc_dma(NEDS * sizeof(*eds), &eds_phys,
	    "the endpoint descriptors")) == NULL)
		return ENOMEM;

	td_free = NTDS;
	for (i = NTDS; i-- > 0;)
		td_put(i);
	for (i = 0; i < NXFERS; i++) {
		xfers[i].next = xfer_free;
		xfer_free = &xfers[i];
	}
	return OK;
}

/*
 * From whatever the firmware left to running, with its ports powered.
 */
int
ohci_hc_start(struct ohci_hc *hc)
{
	uint32_t v, fm, a;
	unsigned i, l, spins;
	void *page;

	v = rd(hc, OHCI_CONTROL);
	if (v & CTL_IR) {
		/* It runs from system management mode; it is asked to stop. */
		wr(hc, OHCI_INTENABLE, INT_OC);
		wr(hc, OHCI_CMDSTATUS, CMD_OCR);
		for (spins = 0; spins < 1000; spins++) {
			if (!(rd(hc, OHCI_CONTROL) & CTL_IR))
				break;
			micro_delay(1000);
		}
		if (spins == 1000)
			log_warn(&xhci_log, "%s: the firmware did not let go; "
			    "taking it\n", hc->name);
	}
	wr(hc, OHCI_INTDISABLE, 0xffffffff);

	if ((page = xhci_alloc_dma(XHCI_PAGE, &hc->page_phys, "the lists")) ==
	    NULL)
		return ENOMEM;
	hc->page = (vir_bytes)page;

	/*
	 * The interrupt endpoints' tree: frame f begins at leaf f, every
	 * node leads to the one that is visited twice as often.
	 */
	for (l = 0; l < NLEVELS; l++)
		for (i = 0; i < (1u << l); i++) {
			skel(hc, (1u << l) - 1 + i)->ctl = ED_SKIP;
			if (l > 0)
				skel(hc, (1u << l) - 1 + i)->next =
				    skel_phys(hc, (1u << (l - 1)) - 1 +
				    i % (1u << (l - 1)));
		}
	for (i = 0; i < 32; i++)
		hcca(hc)->table[i] = skel_phys(hc, 31 + i);
	skel(hc, SKEL_CONTROL)->ctl = ED_SKIP;
	skel(hc, SKEL_BULK)->ctl = ED_SKIP;

	/*
	 * Reset.  The length of a frame is the firmware's to have tuned, and
	 * the reset loses it.  After it the controller sleeps, and has to be
	 * running again within two milliseconds or it is asleep for good.
	 */
	fm = rd(hc, OHCI_FMINTERVAL) & 0x3fff;
	if (fm < 11000 || fm > 13000)
		fm = 11999;
	v = rd(hc, OHCI_CONTROL) & CTL_RWC;
	wr(hc, OHCI_CONTROL, v);
	micro_delay(50000);
	wr(hc, OHCI_CMDSTATUS, CMD_HCR);
	for (spins = 0; spins < 100; spins++) {
		micro_delay(10);
		if (!(rd(hc, OHCI_CMDSTATUS) & CMD_HCR))
			break;
	}
	if (spins == 100) {
		log_warn(&xhci_log, "%s: the reset does not end\n", hc->name);
		return EIO;
	}

	wr(hc, OHCI_CONTROL_HEAD, skel_phys(hc, SKEL_CONTROL));
	wr(hc, OHCI_BULK_HEAD, skel_phys(hc, SKEL_BULK));
	wr(hc, OHCI_HCCA, (uint32_t)hc->page_phys);
	/* The most data in a full-speed packet's time (OHCI 1.0a, 5.4). */
	wr(hc, OHCI_FMINTERVAL, ((rd(hc, OHCI_FMINTERVAL) & 0x80000000) ^
	    0x80000000) | (((fm - 210) * 6 / 7) << 16) | fm);
	wr(hc, OHCI_PERIODICSTART, fm * 9 / 10);
	wr(hc, OHCI_INTSTATUS, 0xffffffff);
	wr(hc, OHCI_CONTROL, v | CTL_CBSR | CTL_PLE | CTL_CLE | CTL_BLE |
	    CTL_OPERATIONAL);

	a = rd(hc, OHCI_RHDESCA);
	hc->nports = a & 0xff;
	if (hc->nports > 15)
		hc->nports = 15;
	wr(hc, OHCI_RHSTATUS, RHS_LPSC);
	for (i = 0; i < hc->nports; i++)
		wr(hc, OHCI_RHPORT(i), PORT_PPS);
	micro_delay(2000 * (a >> 24));

	if ((rd(hc, OHCI_CONTROL) & CTL_HCFS) != CTL_OPERATIONAL) {
		log_warn(&xhci_log, "%s: does not run: control 0x%x\n",
		    hc->name, rd(hc, OHCI_CONTROL));
		return EIO;
	}
	return OK;
}

/* It holds addresses of this process's memory: nothing is to use them now. */
void
ohci_hc_stop(struct ohci_hc *hc)
{
	wr(hc, OHCI_INTDISABLE, 0xffffffff);
	wr(hc, OHCI_CONTROL, 0);
	wr(hc, OHCI_CMDSTATUS, CMD_HCR);
	micro_delay(1000);
}
