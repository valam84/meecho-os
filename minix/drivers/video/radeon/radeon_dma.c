/*
 * The first asynchronous DMA engine: fills and copies memory while the
 * processor does something else, and needs no firmware to do so.
 *
 * It works on video memory only - its ring, what it reads and what it
 * writes are all in the room radeon_room() found.  Its addresses are the
 * GPU's own, with no page table between.
 */
#include <string.h>

#include "radeon.h"

#define RING_BYTES	4096
#define RING_LOG2	10		/* of its size in dwords */
#define FENCE		RING_BYTES	/* a word after the ring */

struct dma {
	struct radeon *rd;
	volatile uint32_t *ring;
	uint32_t wptr;			/* dwords, never wrapped */
	uint32_t seq;
	uint32_t misc, cntl;		/* as they were */
};

static void
put(struct dma *d, uint32_t v)
{
	d->ring[d->wptr++ % (RING_BYTES / 4)] = v;
}

/* Start what was put. */
static void
go(struct dma *d)
{
	struct radeon *rd = d->rd;
	uint64_t fence = rd->vram_start + rd->room + FENCE;

	put(d, DMA_PACKET(DMA_PACKET_FENCE, 0));
	put(d, (uint32_t)fence);
	put(d, (uint32_t)(fence >> 32) & 0xff);
	put(d, ++d->seq);
	while (d->wptr % 16 != 0)
		put(d, DMA_PACKET(DMA_PACKET_NOP, 0));

	radeon_hdp_flush(rd);
	wr32(rd, DMA_RB_WPTR, d->wptr * 4 % RING_BYTES);
}

static int
done(struct dma *d)
{
	if ((rd32(d->rd, DMA_RB_RPTR) & 0x3fffc) != d->wptr * 4 % RING_BYTES)
		return 0;
	/* All fetched; the fence says that it is also done. */
	radeon_hdp_flush(d->rd);
	return d->ring[FENCE / 4] == d->seq;
}

/* Start it and wait for it; microseconds, or 0 for never. */
static uint32_t
run(struct dma *d)
{
	uint64_t t0 = radeon_now(), t;

	go(d);
	do {
		t = radeon_now() - t0;
		if (done(d))
			return (uint32_t)t + 1;
	} while (t < 500000);
	return 0;
}

static void
dma_fill(struct dma *d, uint64_t dst, uint32_t dwords, uint32_t v)
{
	uint32_t n;

	for (; dwords > 0; dwords -= n, dst += 4ull * n) {
		n = dwords < DMA_MAX_DWORDS ? dwords : DMA_MAX_DWORDS;
		put(d, DMA_PACKET(DMA_PACKET_CONSTANT_FILL, n));
		put(d, (uint32_t)dst);
		put(d, v);
		put(d, ((uint32_t)(dst >> 32) & 0xff) << 16);
	}
}

static void
dma_copy(struct dma *d, uint64_t dst, uint64_t src, uint32_t dwords)
{
	uint32_t n;

	for (; dwords > 0; dwords -= n, dst += 4ull * n, src += 4ull * n) {
		n = dwords < DMA_MAX_DWORDS ? dwords : DMA_MAX_DWORDS;
		put(d, DMA_PACKET(DMA_PACKET_COPY, n));
		put(d, (uint32_t)dst);
		put(d, (uint32_t)src);
		put(d, (uint32_t)(dst >> 32) & 0xff);
		put(d, (uint32_t)(src >> 32) & 0xff);
	}
}

/* The engine on, with an empty ring. */
static void
begin(struct dma *d, struct radeon *rd)
{
	unsigned i;

	memset(d, 0, sizeof(*d));
	d->rd = rd;
	d->ring = (volatile uint32_t *)rd->mem;
	for (i = 0; i < FENCE / 4 + 1; i++)
		d->ring[i] = DMA_PACKET(DMA_PACKET_NOP, 0);

	/* A flush also forgets what was read before the engine wrote. */
	d->misc = rd32(rd, HDP_MISC_CNTL);
	wr32(rd, HDP_MISC_CNTL, d->misc | HDP_FLUSH_INVALIDATE_CACHE);

	wr32(rd, DMA_SEM_INCOMPLETE_TIMER_CNTL, 0);
	wr32(rd, DMA_SEM_WAIT_FAIL_TIMER_CNTL, 0);
	wr32(rd, DMA_RB_CNTL, RING_LOG2 << 1);
	wr32(rd, DMA_RB_RPTR, 0);
	wr32(rd, DMA_RB_WPTR, 0);
	wr32(rd, DMA_RB_RPTR_ADDR_HI, 0);
	wr32(rd, DMA_RB_RPTR_ADDR_LO, 0);
	wr32(rd, DMA_RB_BASE, (uint32_t)((rd->vram_start + rd->room) >> 8));
	wr32(rd, DMA_IB_CNTL, 0);
	d->cntl = rd32(rd, DMA_CNTL);
	wr32(rd, DMA_CNTL, d->cntl & ~(CTXEMPTY_INT_ENABLE | TRAP_ENABLE));
	wr32(rd, DMA_RB_CNTL, RING_LOG2 << 1 | DMA_RB_ENABLE);
}

static void
end(struct dma *d)
{
	struct radeon *rd = d->rd;

	wr32(rd, DMA_RB_CNTL, RING_LOG2 << 1);
	wr32(rd, DMA_CNTL, d->cntl);
	wr32(rd, HDP_MISC_CNTL, d->misc);
}

/*
 * For radeon_show.c: copies from one of the two frames to the other, one at a
 * time, while the processor draws.
 */
static struct dma show;

int
radeon_dma_start(struct radeon *rd)
{
	if (rd32(rd, DMA_RB_CNTL) & DMA_RB_ENABLE)
		return -1;
	begin(&show, rd);
	return 0;
}

void
radeon_dma_stop(void)
{
	end(&show);
}

/* Rows y0 to y1 of frame "to", from the other. */
void
radeon_dma_rows(struct radeon *rd, int to, uint32_t y0, uint32_t y1)
{
	uint64_t a = rd->vram_start + rd->room + RADEON_RING +
	    (uint64_t)y0 * rd->pitch;

	dma_copy(&show, a + (uint64_t)to * rd->frame_size,
	    a + (uint64_t)(to ^ 1) * rd->frame_size,
	    (y1 - y0) * (rd->pitch / 4));
	go(&show);
}

/* Until the last copy is done; nonzero if it never is. */
int
radeon_dma_wait(void)
{
	uint64_t limit = radeon_now() + 100000;

	while (!done(&show))
		if (radeon_now() > limit)
			return -1;
	return 0;
}

#define SAMPLE	509			/* dwords between two looked at */
#define PATTERN(i)	((uint32_t)(i) * 2654435761u)

void
radeon_dma_test(struct radeon *rd)
{
	struct dma d;
	volatile uint32_t *a, *b;
	uint64_t ga, gb;
	uint32_t dwords, i, tfill, tcopy, bad = 0;
	const char *why;

	if ((why = radeon_room(rd)) != NULL) {
		radeon_say("DMA: not tried: %s\n", why);
		return;
	}
	if (rd32(rd, DMA_RB_CNTL) & DMA_RB_ENABLE) {
		radeon_say("DMA: not tried: the firmware is using it\n");
		return;
	}
	a = (volatile uint32_t *)(rd->mem + RADEON_RING);
	b = (volatile uint32_t *)(rd->mem + RADEON_RING + rd->frame_size);
	ga = rd->vram_start + rd->room + RADEON_RING;
	gb = ga + rd->frame_size;
	/* All but the last dword, which must stay as it is. */
	dwords = rd->frame_size / 4 - 1;

	a[dwords] = b[dwords] = 0x600dda7a;
	begin(&d, rd);

	dma_fill(&d, ga, dwords, 0xa5c3f00f);
	if ((tfill = run(&d)) == 0) {
		why = "the fill did not end";
		goto out;
	}
	for (i = 0; i < dwords; i += SAMPLE)
		bad += a[i] != 0xa5c3f00f;
	bad += a[dwords - 1] != 0xa5c3f00f;

	for (i = 0; i < dwords; i++) {
		a[i] = PATTERN(i);
		b[i] = 0;
	}
	dma_copy(&d, gb, ga, dwords);
	if ((tcopy = run(&d)) == 0) {
		why = "the copy did not end";
		goto out;
	}
	for (i = 0; i < dwords; i += SAMPLE)
		bad += b[i] != PATTERN(i);
	bad += b[dwords - 1] != PATTERN(dwords - 1);
	if (a[dwords] != 0x600dda7a || b[dwords] != 0x600dda7a)
		why = "it wrote past the end";
	else if (bad != 0)
		why = "wrong data";

out:
	i = rd32(rd, DMA_STATUS_REG);
	if (why != NULL)
		radeon_say("DMA: FAILED: %s; %u bad, status %08x rptr %x "
		    "wptr %x fence %x\n", why, bad, i, rd32(rd, DMA_RB_RPTR),
		    rd32(rd, DMA_RB_WPTR), d.ring[FENCE / 4]);
	else
		radeon_say("DMA: right; fills %u MB/s, copies %u MB/s\n",
		    (unsigned)(4ull * dwords / tfill),
		    (unsigned)(4ull * dwords / tcopy));
	end(&d);
}
