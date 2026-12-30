/*
 * An interrupt at the start of every frame.
 *
 * The GPU's interrupt controller writes what happened into a ring, here in
 * video memory, and then interrupts.  Linux starts the RLC, a small
 * processor with firmware of its own, before this; nothing says that the
 * controller needs it for the display, and trying is how to find out.
 */
#include "radeon.h"

#define RING_OFF	8192		/* after the DMA engine's */
#define RING_BYTES	4096
#define RING_LOG2	10
#define ENTRY		16

static uint32_t rptr, old_int, old_int2, old_ih, old_misc, old_mask;

void
radeon_irq_start(struct radeon *rd, int msi)
{
	uint32_t o = rd->crtc[rd->cur].off;
	uint64_t a = rd->vram_start + rd->room;
	int i;

	for (i = 0; i < RING_BYTES; i += 4)
		*(volatile uint32_t *)(rd->mem + RING_OFF + i) = 0;
	old_misc = rd32(rd, HDP_MISC_CNTL);
	wr32(rd, HDP_MISC_CNTL, old_misc | HDP_FLUSH_INVALIDATE_CACHE);
	radeon_hdp_flush(rd);

	old_mask = rd32(rd, INT_MASK + o);
	old_int = rd32(rd, INTERRUPT_CNTL);
	old_int2 = rd32(rd, INTERRUPT_CNTL2);
	old_ih = rd32(rd, IH_CNTL);
	wr32(rd, IH_RB_CNTL, 0);
	wr32(rd, INTERRUPT_CNTL2, (uint32_t)(a >> 8));
	wr32(rd, INTERRUPT_CNTL, (old_int & ~IH_DUMMY_RD_OVERRIDE) |
	    IH_REQ_NONSNOOP_EN);		/* the ring is video memory */
	wr32(rd, IH_RB_BASE, (uint32_t)((a + RING_OFF) >> 8));
	wr32(rd, IH_RB_CNTL, IH_WPTR_OVERFLOW_ENABLE | IH_WPTR_OVERFLOW_CLEAR |
	    RING_LOG2 << 1);
	wr32(rd, IH_RB_RPTR, 0);
	wr32(rd, IH_RB_WPTR, 0);
	rptr = 0;
	wr32(rd, VBLANK_STATUS + o, VBLANK_ACK);
	wr32(rd, INT_MASK + o, VBLANK_INT_MASK);
	wr32(rd, IH_CNTL, MC_WRREQ_CREDIT(0x10) | MC_WR_CLEAN_CNT(0x10) |
	    (msi ? RPTR_REARM : 0) | ENABLE_INTR);
	wr32(rd, IH_RB_CNTL, IH_WPTR_OVERFLOW_ENABLE | RING_LOG2 << 1 |
	    IH_RB_ENABLE);
	(void)rd32(rd, IH_RB_CNTL);
}

unsigned
radeon_irq_take(struct radeon *rd)
{
	uint32_t o = rd->crtc[rd->cur].off, wptr, src;
	unsigned n = 0, left = 2 * RING_BYTES / ENTRY;

	/*
	 * Until the ring is seen empty after the cause was acknowledged: an
	 * MSI is one message, and what comes while this runs brings another
	 * only once the read pointer has been written.
	 */
	for (;;) {
		if (rd32(rd, VBLANK_STATUS + o) & VBLANK_OCCURRED)
			wr32(rd, VBLANK_STATUS + o, VBLANK_ACK);
		wptr = rd32(rd, IH_RB_WPTR);
		if (wptr & IH_WPTR_OVERFLOW)
			wr32(rd, IH_RB_CNTL, rd32(rd, IH_RB_CNTL) |
			    IH_WPTR_OVERFLOW_CLEAR);
		wptr &= RING_BYTES - ENTRY;
		if (wptr == rptr || left == 0)
			break;
		radeon_hdp_flush(rd);
		for (; rptr != wptr && left > 0; left--) {
			src = *(volatile uint32_t *)(rd->mem + RING_OFF +
			    rptr) & 0xff;
			n += src == (uint32_t)rd->cur + 1;
			rptr = (rptr + ENTRY) % RING_BYTES;
		}
		wr32(rd, IH_RB_RPTR, rptr);
	}
	return n;
}

void
radeon_irq_stop(struct radeon *rd)
{
	uint32_t o = rd->crtc[rd->cur].off;

	wr32(rd, INT_MASK + o, old_mask);
	wr32(rd, VBLANK_STATUS + o, VBLANK_ACK);
	wr32(rd, IH_RB_CNTL, 0);
	wr32(rd, IH_CNTL, old_ih & ~ENABLE_INTR);
	wr32(rd, IH_RB_RPTR, 0);
	wr32(rd, IH_RB_WPTR, 0);
	wr32(rd, INTERRUPT_CNTL, old_int);
	wr32(rd, INTERRUPT_CNTL2, old_int2);
	wr32(rd, HDP_MISC_CNTL, old_misc);
	(void)rd32(rd, IH_RB_CNTL);
}
