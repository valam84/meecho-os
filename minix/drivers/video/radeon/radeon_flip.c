/*
 * Showing another frame at the moment the screen starts a new one.
 *
 * The mode is the firmware's and stays so: all that changes is the address
 * the display controller reads its picture from, which it takes over between
 * two frames by itself.
 */
#include <string.h>

#include "radeon.h"

#define MB	(1024u * 1024)

/*
 * Make sure that this screen is one whose address may be changed, and find
 * video memory nobody shows for the rings and two frames of its size.
 */
const char *
radeon_room(struct radeon *rd)
{
	const struct radeon_crtc *c;
	uint64_t end = 0, e, need, limit;
	int i;

	if (rd->mem != NULL)
		return NULL;
	if (rd->cur < 0)
		return "no screen shows the boot loader's frame";
	c = &rd->crtc[rd->cur];
	if (rd->mhz == 0)
		return "the screen's frame counter stands still";
	if (rd->mhz < 20000 || rd->mhz > 300000)
		return "the screen's frame counter makes no sense";
	if (!c->grph || GRPH_DEPTH(c->ctl) != GRPH_DEPTH_32BPP ||
	    GRPH_FORMAT(c->ctl) != GRPH_FORMAT_ARGB8888 || rd->scr_bpp != 32)
		return "the frame is not of 32-bit pixels";
	if (GRPH_ARRAY_MODE(c->ctl) > GRPH_ARRAY_LINEAR_ALIGNED)
		return "the frame is tiled";
	if (c->pitch * 4 != rd->scr_pitch || c->pitch < rd->scr_width ||
	    rd->scr_height == 0 || rd->scr_height > 16384 || c->pitch > 16384)
		return "the frame's size is not what the boot loader said";
	if (c->update & GRPH_UPDATE_LOCK)
		return "the firmware left the screen's registers locked";

	limit = rd->vram_size < rd->vram_bar_size ? rd->vram_size :
	    rd->vram_bar_size;
	for (i = 0; i < RADEON_CRTCS; i++) {
		if (!rd->crtc[i].on)
			continue;
		if (rd->crtc[i].surf < rd->vram_start)
			return "a screen's frame is not in video memory";
		e = rd->crtc[i].surf - rd->vram_start +
		    (uint64_t)rd->crtc[i].pitch * 4 * rd->crtc[i].yend;
		if (i == rd->cur)
			e = rd->crtc[i].surf - rd->vram_start +
			    (uint64_t)rd->scr_pitch * rd->scr_height;
		if (e > end)
			end = e;
	}
	end = (end + MB - 1) / MB * MB;
	rd->frame_size = (rd->scr_pitch * rd->scr_height + 0xffff) & ~0xffffu;
	need = RADEON_RING + 2ull * rd->frame_size;
	if (end + need > limit)
		return "no room in video memory for two more frames";
	rd->room = (uint32_t)end;
	if ((rd->mem = radeon_map_vram(rd, rd->room, need)) == NULL)
		return "video memory could not be mapped";
	return NULL;
}

/*
 * What the processor wrote to video memory has to be in the memory, not on
 * its way there, before the GPU looks at it.
 */
void
radeon_hdp_flush(struct radeon *rd)
{
	__sync_synchronize();
	wr32(rd, HDP_MEM_COHERENCY_FLUSH_CNTL, 1);
	(void)rd32(rd, HDP_MEM_COHERENCY_FLUSH_CNTL);
}

/* Show the frame at this offset in video memory from the next frame on. */
void
radeon_flip(struct radeon *rd, uint64_t vram_off)
{
	uint32_t o = rd->crtc[rd->cur].off;
	uint64_t a = rd->vram_start + vram_off;

	radeon_hdp_flush(rd);

	/* The low half is what makes it take effect, so it goes last. */
	wr32(rd, GRPH_PRIMARY_SURFACE_ADDRESS_HIGH + o, (uint32_t)(a >> 32));
	wr32(rd, GRPH_PRIMARY_SURFACE_ADDRESS + o, (uint32_t)a);
	(void)rd32(rd, GRPH_PRIMARY_SURFACE_ADDRESS + o);
}

/* Wait until the last flip is on the screen; nonzero if it never is. */
int
radeon_flip_wait(struct radeon *rd, uint32_t timeout)
{
	uint32_t o = rd->crtc[rd->cur].off;
	uint64_t limit = radeon_now() + timeout;

	while (rd32(rd, GRPH_UPDATE + o) & GRPH_SURFACE_UPDATE_PENDING)
		if (radeon_now() > limit)
			return -1;
	return 0;
}

static void
fill(struct radeon *rd, volatile uint8_t *frame, unsigned x, unsigned w,
	uint32_t colour)
{
	volatile uint32_t *p;
	unsigned y, i;

	for (y = 0; y < rd->scr_height; y++) {
		p = (volatile uint32_t *)(frame + (size_t)y * rd->scr_pitch) +
		    x;
		for (i = 0; i < w; i++)
			p[i] = colour;
	}
}

#define BACK	0x00182028
#define STEP	8

/*
 * A bar across the whole height goes from left to right and round again.
 * First drawn straight onto the shown frame, as everything is today: red.
 * Then drawn on a hidden frame and flipped to: green.  A torn frame breaks
 * the bar's edge; a missed one makes it jump, and is counted.
 */
void
radeon_flip_test(struct radeon *rd, unsigned seconds)
{
	uint32_t o, old_flip, n, was, bar, x = 0, px[2] = { 0, 0 };
	uint32_t late = 0, worst = 0;
	volatile uint8_t *frame[2];
	uint64_t home, t, t0, off[2];
	unsigned i, frames = 0, b = 0;
	const char *why;

	if ((why = radeon_room(rd)) != NULL) {
		radeon_say("FLIP: not tried: %s\n", why);
		return;
	}
	o = rd->crtc[rd->cur].off;
	home = rd->crtc[rd->cur].surf - rd->vram_start;
	bar = rd->scr_width / 10;
	for (i = 0; i < 2; i++) {
		off[i] = rd->room + RADEON_RING + i * rd->frame_size;
		frame[i] = rd->mem + RADEON_RING + i * rd->frame_size;
	}

	t0 = radeon_now();
	fill(rd, frame[0], 0, rd->scr_width, BACK);
	fill(rd, frame[1], 0, rd->scr_width, BACK);
	__sync_synchronize();
	t = radeon_now() - t0;
	radeon_say("the processor fills video memory at %u MB/s\n",
	    (unsigned)(8ull * rd->scr_width * rd->scr_height / (t ? t : 1)));

	old_flip = rd32(rd, GRPH_FLIP_CONTROL + o);
	wr32(rd, GRPH_FLIP_CONTROL + o, 0);	/* between frames, not lines */

	radeon_flip(rd, off[0]);
	if (radeon_flip_wait(rd, 200000) != 0) {
		why = "the screen did not take the new address";
		goto out;
	}

	/* Red: at the screen's own rate, but without asking where it is. */
	t0 = radeon_now();
	frames = rd->mhz * seconds / 1000;
	for (i = 0; i < frames; i++) {
		fill(rd, frame[0], px[0], bar, BACK);
		fill(rd, frame[0], x, bar, 0x00e04040);
		px[0] = x;
		x = x + STEP + bar <= rd->scr_width ? x + STEP : 0;
		while (radeon_now() - t0 < (i + 1) * 1000000000ull / rd->mhz)
			;
	}
	fill(rd, frame[0], 0, rd->scr_width, BACK);
	px[0] = 0;

	/* Green. */
	was = rd32(rd, CRTC_STATUS_FRAME_COUNT + o) & FRAME_COUNT_MASK;
	for (i = 0; i < frames; i++) {
		b ^= 1;
		fill(rd, frame[b], px[b], bar, BACK);
		fill(rd, frame[b], x, bar, 0x0040c060);
		px[b] = x;
		x = x + STEP + bar <= rd->scr_width ? x + STEP : 0;
		t = radeon_now();
		radeon_flip(rd, off[b]);
		if (radeon_flip_wait(rd, 200000) != 0) {
			why = "a flip was not taken";
			break;
		}
		t = radeon_now() - t;
		if (t > worst)
			worst = (uint32_t)t;
		n = rd32(rd, CRTC_STATUS_FRAME_COUNT + o) & FRAME_COUNT_MASK;
		if (i > 0 && ((n - was) & FRAME_COUNT_MASK) != 1)
			late++;
		was = n;
	}

out:
	/* The console's frame, and the registers as they were. */
	radeon_flip(rd, home);
	if (radeon_flip_wait(rd, 200000) != 0 && why == NULL)
		why = "the way back was not taken";
	wr32(rd, GRPH_FLIP_CONTROL + o, old_flip);
	if (why != NULL)
		radeon_say("FLIP: FAILED: %s\n", why);
	else
		radeon_say("FLIP: %u frames shown, %u not in step, longest "
		    "wait %u us\n", frames, late, worst);
}
