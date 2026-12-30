/*
 * Frames drawn in ordinary memory, shown without a tear.
 *
 * Two frames in video memory: one on the screen, one behind it.  What is new
 * is copied to the hidden one and the screen's address changed, which the
 * hardware does between two refreshes.  Then the drawing may go on, while
 * the change is still on its way.  Another frame before that has happened
 * waits for it, and with it whoever draws: that is what keeps a program that
 * draws faster than the screen at the screen's pace.
 *
 * The hidden frame is one behind, so it gets what is new now and what was new
 * the last time.  The latter is on the screen, in video memory: if it is much,
 * the card's DMA engine copies it over (s->dma), several times as fast as the
 * processor, which draws meanwhile.
 */
#include <string.h>

#include "radeon.h"

void
radeon_area_all(struct radeon_area *a)
{
	a->n = RADEON_RECTS + 1;
}

/* Add a rectangle, as far as it is on the screen. */
void
radeon_area_add(const struct radeon *rd, struct radeon_area *a, int64_t x,
	int64_t y, uint64_t w, uint64_t h)
{
	int64_t x1 = x + (int64_t)w, y1 = y + (int64_t)h;

	x = x < 0 ? 0 : x;
	y = y < 0 ? 0 : y;
	x1 = x1 > rd->width ? rd->width : x1;
	y1 = y1 > rd->height ? rd->height : y1;
	if (x >= x1 || y >= y1 || a->n > RADEON_RECTS)
		return;
	if (a->n == RADEON_RECTS) {
		radeon_area_all(a);
		return;
	}
	a->r[a->n].x0 = (uint32_t)x;
	a->r[a->n].x1 = (uint32_t)x1;
	a->r[a->n].y0 = (uint32_t)y;
	a->r[a->n++].y1 = (uint32_t)y1;
}

static void
area_join(struct radeon_area *a, const struct radeon_area *b)
{
	unsigned i;

	if (b->n > RADEON_RECTS || a->n + b->n > RADEON_RECTS) {
		radeon_area_all(a);
		return;
	}
	for (i = 0; i < b->n; i++)
		a->r[a->n++] = b->r[i];
}

static uint64_t
frame_off(const struct radeon *rd, int i)
{
	return rd->room + RADEON_RING + (uint64_t)i * rd->frame_size;
}

static void
copy(struct radeon *rd, struct radeon_show *s, int to, uint32_t x0,
	uint32_t x1, uint32_t y0, uint32_t y1)
{
	volatile uint8_t *d = rd->mem + RADEON_RING +
	    (size_t)to * rd->frame_size;
	const uint8_t *p;
	volatile uint64_t *q;
	uint32_t y, x;

	/* Even ends, for whole 64-bit writes: a frame's row has room. */
	x0 &= ~1u;
	x1 = (x1 + 1) & ~1u;
	for (y = y0; y < y1; y++) {
		p = s->src + (size_t)y * rd->pitch;
		q = (volatile uint64_t *)(d + (size_t)y * rd->pitch) + x0 / 2;
		for (x = x0; x < x1; x += 2)
			*q++ = *(const uint64_t *)(p + (size_t)x * 4);
	}
	s->pixels += (uint64_t)(x1 - x0) * (y1 - y0);
}

static void
copy_area(struct radeon *rd, struct radeon_show *s, int to,
	const struct radeon_area *a)
{
	unsigned i;

	if (a->n > RADEON_RECTS)
		copy(rd, s, to, 0, rd->width, 0, rd->height);
	else for (i = 0; i < a->n; i++)
		copy(rd, s, to, a->r[i].x0, a->r[i].x1, a->r[i].y0,
		    a->r[i].y1);
}

#define WORTH	65536		/* pixels, for less the processor is as fast */

/*
 * The hidden frame has just been taken off the screen, and lacks what the one
 * on it has.  Whole rows: all that is on the screen is right for it.
 */
static void
catch_up(struct radeon *rd, struct radeon_show *s)
{
	struct radeon_area *a = &s->need[s->front ^ 1];
	uint32_t y0 = rd->height, y1 = 0;
	uint64_t n = 0;
	unsigned i;

	if (a->n > RADEON_RECTS) {
		y0 = 0;
		y1 = rd->height;
		n = WORTH;
	} else for (i = 0; i < a->n; i++) {
		y0 = a->r[i].y0 < y0 ? a->r[i].y0 : y0;
		y1 = a->r[i].y1 > y1 ? a->r[i].y1 : y1;
		n += (uint64_t)(a->r[i].x1 - a->r[i].x0) *
		    (a->r[i].y1 - a->r[i].y0);
	}
	if (n < WORTH)
		return;
	radeon_dma_rows(rd, s->front ^ 1, y0, y1);
	a->n = 0;
	s->moving = 1;
	s->dmas++;
}

/* The engine is done with the hidden frame, or will not be used again. */
static void
caught_up(struct radeon *rd, struct radeon_show *s)
{
	(void)rd;
	if (!s->moving)
		return;
	s->moving = 0;
	if (radeon_dma_wait() == 0)
		return;
	radeon_say("the DMA engine does not answer; the processor copies\n");
	s->dma = 0;
	radeon_dma_stop();
	radeon_area_all(&s->need[s->front ^ 1]);
}

/*
 * Copy to the hidden frame, and send it to the screen.  The rows are read
 * from memory the client can write: whatever is found there is a colour.
 */
static void
start(struct radeon *rd, struct radeon_show *s)
{
	int back = s->front ^ 1;
	uint64_t t = radeon_now();

	area_join(&s->need[0], &s->next);
	area_join(&s->need[1], &s->next);
	s->next.n = 0;
	caught_up(rd, s);
	copy_area(rd, s, back, &s->need[back]);
	s->need[back].n = 0;
	radeon_flip(rd, frame_off(rd, back));
	t = radeon_now() - t;
	if (t > s->worst)
		s->worst = (uint32_t)t;
	s->flipping = 1;
	s->queued = 0;
	s->flip_seq = s->next_seq;
	s->flips++;
}

/* The first frame is to be shown by radeon_native(). */
void
radeon_show_init(struct radeon *rd, struct radeon_show *s, const uint8_t *src)
{
	memset(s, 0, sizeof(*s));
	s->src = src;
	copy(rd, s, 0, 0, rd->width, 0, rd->height);
	copy(rd, s, 1, 0, rd->width, 0, rd->height);
	s->pixels = 0;
}

/*
 * Show src as it is now, new where the area says.  Zero, or -1 if the one
 * before still waits.  If s->queued is set after it, src must stay as it is
 * until radeon_progress() says RADEON_FREE.
 */
int
radeon_present(struct radeon *rd, struct radeon_show *s,
	const struct radeon_area *a, uint64_t seq)
{
	if (s->queued)
		return -1;
	area_join(&s->next, a);
	s->next_seq = seq;
	if (s->flipping)
		s->queued = 1;
	else
		start(rd, s);
	return 0;
}

/* To be called when the screen has started a new frame, or may have. */
int
radeon_progress(struct radeon *rd, struct radeon_show *s)
{
	uint32_t o = rd->crtc[rd->cur].off;

	if (!s->flipping || (rd32(rd, GRPH_UPDATE + o) &
	    GRPH_SURFACE_UPDATE_PENDING))
		return 0;
	s->flipping = 0;
	s->front ^= 1;
	s->seq = s->flip_seq;
	s->time = radeon_now();
	if (s->dma)
		catch_up(rd, s);
	if (!s->queued)
		return RADEON_SHOWN;
	start(rd, s);
	return RADEON_SHOWN | RADEON_FREE;
}

/*
 * Straight onto the frame on the screen: the console, whose text does not
 * move, and which has nobody to wait for the screen.
 */
void
radeon_direct(struct radeon *rd, struct radeon_show *s,
	const struct radeon_area *a)
{
	area_join(&s->need[s->front ^ 1], a);
	copy_area(rd, s, s->front, a);
	if (s->flipping)
		copy_area(rd, s, s->front ^ 1, a);
	radeon_hdp_flush(rd);
}

/* Before the engine is stopped by whoever started it. */
void
radeon_show_rest(struct radeon *rd, struct radeon_show *s)
{
	caught_up(rd, s);
	if (s->dma)
		radeon_dma_stop();
	s->dma = 0;
}
