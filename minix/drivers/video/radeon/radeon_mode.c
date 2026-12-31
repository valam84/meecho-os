/*
 * The panel's own size, without setting a mode.
 *
 * The firmware runs the panel at its full resolution and has the display
 * controller stretch a small frame over it.  So the clocks, the timing and
 * the link are right already; what changes is how large a frame is fetched,
 * and that nothing stretches it.  Linux has the video BIOS switch the scaler
 * off (atombios_scaler_setup).  The one enable bit is not all of that: the
 * number of lines and pixels the filter mixes, its automatic mode and the
 * sharpening keep working on a picture that is not stretched, and it comes out
 * blurred and double.  Linux's other driver says so in dce_transform.c ("can
 * cause glitches even when the scaler is off"), and the laptop showed it.
 *
 * Everything written is remembered first, and put back by radeon_restore() -
 * also by the next instance of the service, if this one died.
 */
#include <string.h>

#include "radeon.h"

#define MAGIC	0x52414431

/* Of the display controller: written back in this order, under both locks. */
static const uint16_t crtc_regs[] = {
	DESKTOP_HEIGHT, PRIORITY_A_CNT, PRIORITY_B_CNT,
	VIEWPORT_START, VIEWPORT_SIZE, SCL_SCALER_ENABLE,
	SCL_BYPASS_CONTROL, SCL_TAP_CONTROL, SCL_AUTOMATIC_MODE_CONTROL,
	SCL_F_SHARP_CONTROL, DC_LB_MEMORY_SPLIT,
	EXT_OVERSCAN_LEFT_RIGHT, EXT_OVERSCAN_TOP_BOTTOM,
	GRPH_SURFACE_OFFSET_X, GRPH_SURFACE_OFFSET_Y, GRPH_X_START,
	GRPH_Y_START, GRPH_X_END, GRPH_Y_END, GRPH_PITCH,
	GRPH_PRIMARY_SURFACE_ADDRESS_HIGH, GRPH_PRIMARY_SURFACE_ADDRESS,
};

/* What stops the engines of an instance that died. */
static const uint16_t chip_regs[] = {
	DMA_RB_CNTL, DMA_CNTL, IH_RB_CNTL, IH_CNTL, INTERRUPT_CNTL,
	INTERRUPT_CNTL2, HDP_MISC_CNTL,
};

#define NCRTC	(sizeof(crtc_regs) / sizeof(crtc_regs[0]))
#define NCHIP	(sizeof(chip_regs) / sizeof(chip_regs[0]))
#define FLIPCTL	(NCRTC + NCHIP)		/* and one more: */
#define INTMASK	(FLIPCTL + 1)
#define DMIF	(INTMASK + 1)

typedef char kept_fits[DMIF < RADEON_KEPT ? 1 : -1];

void
radeon_keep(const struct radeon *rd, struct radeon_home *h)
{
	unsigned i;

	memset(h, 0, sizeof(*h));
	h->off = rd->crtc[rd->cur].off;
	for (i = 0; i < NCRTC; i++)
		h->r[i] = rd32(rd, crtc_regs[i] + h->off);
	for (i = 0; i < NCHIP; i++)
		h->r[NCRTC + i] = rd32(rd, chip_regs[i]);
	h->r[FLIPCTL] = rd32(rd, GRPH_FLIP_CONTROL + h->off);
	h->r[INTMASK] = rd32(rd, INT_MASK + h->off);
	h->r[DMIF] = rd32(rd, DMIF_BUFFER_CONTROL(rd->cur));
	h->crtc = rd->cur;
	h->magic = MAGIC;
}

static void
lock(struct radeon *rd, uint32_t off, int on)
{
	uint32_t g = rd32(rd, GRPH_UPDATE + off) & ~GRPH_UPDATE_LOCK;
	uint32_t s = rd32(rd, SCL_UPDATE + off) & ~SCL_UPDATE_LOCK;

	wr32(rd, GRPH_UPDATE + off, g | (on ? GRPH_UPDATE_LOCK : 0));
	wr32(rd, SCL_UPDATE + off, s | (on ? SCL_UPDATE_LOCK : 0));
	(void)rd32(rd, SCL_UPDATE + off);
}

/* Wait for the next frame, or two; nonzero if the address is not taken. */
static int
settle(struct radeon *rd, uint32_t off)
{
	uint64_t limit = radeon_now() + 200000;

	while (rd32(rd, GRPH_UPDATE + off) & GRPH_SURFACE_UPDATE_PENDING)
		if (radeon_now() > limit)
			return -1;
	return 0;
}

static void
set_dmif(struct radeon *rd, unsigned crtc, uint32_t n)
{
	uint64_t limit = radeon_now() + 100000;
	uint32_t r = DMIF_BUFFER_CONTROL(crtc);

	if ((rd32(rd, r) & DMIF_BUFFERS_ALLOCATED) == n)
		return;
	wr32(rd, r, n);
	while (!(rd32(rd, r) & DMIF_BUFFERS_COMPLETED) && radeon_now() < limit)
		;
}

int
radeon_restore(struct radeon *rd, const struct radeon_home *h)
{
	unsigned i;
	int r;

	if (h->magic != MAGIC || h->off >= 0x10000 || h->crtc >= RADEON_CRTCS)
		return -1;
	wr32(rd, INT_MASK + h->off, h->r[INTMASK]);
	set_dmif(rd, h->crtc, h->r[DMIF] & DMIF_BUFFERS_ALLOCATED);
	for (i = 0; i < NCHIP; i++)
		wr32(rd, chip_regs[i], h->r[NCRTC + i]);
	lock(rd, h->off, 1);
	for (i = 0; i < NCRTC; i++)
		wr32(rd, crtc_regs[i] + h->off, h->r[i]);
	lock(rd, h->off, 0);
	r = settle(rd, h->off);
	wr32(rd, GRPH_FLIP_CONTROL + h->off, h->r[FLIPCTL]);
	return r;
}

/* Have radeon_room() look for frames of the panel's size, if it has one. */
void
radeon_want_native(struct radeon *rd)
{
	const struct radeon_crtc *c;

	if (rd->cur < 0)
		return;
	c = &rd->crtc[rd->cur];
	if (c->hactive < rd->scr_width || c->hactive >= c->htotal ||
	    c->vactive < rd->scr_height || c->vactive >= c->vtotal ||
	    c->hactive > 4096 || c->vactive > 4096)
		return;
	rd->width = c->hactive;
	rd->height = c->vactive;
	/* Rows start at a multiple of 64 pixels. */
	rd->pitch = ((rd->width + 63) & ~63u) * 4;
}

/* Fetch frames of rd->width x rd->height, beginning with this one. */
void
radeon_native(struct radeon *rd, uint64_t vram_off)
{
	uint32_t o = rd->crtc[rd->cur].off;
	uint64_t a = rd->vram_start + vram_off;

	radeon_hdp_flush(rd);
	/* A new address counts from the next frame, not the next line. */
	wr32(rd, GRPH_FLIP_CONTROL + o, 0);

	lock(rd, o, 1);
	/*
	 * The marks were made for the small frame.  This makes the screen's
	 * reads go first always, which Linux does when the marks would not do.
	 */
	wr32(rd, PRIORITY_A_CNT + o, (rd32(rd, PRIORITY_A_CNT + o) & 0x7fff) |
	    PRIORITY_ALWAYS_ON);
	wr32(rd, PRIORITY_B_CNT + o, (rd32(rd, PRIORITY_B_CNT + o) & 0x7fff) |
	    PRIORITY_ALWAYS_ON);
	wr32(rd, GRPH_SURFACE_OFFSET_X + o, 0);
	wr32(rd, GRPH_SURFACE_OFFSET_Y + o, 0);
	wr32(rd, GRPH_X_START + o, 0);
	wr32(rd, GRPH_Y_START + o, 0);
	wr32(rd, GRPH_X_END + o, rd->width);
	wr32(rd, GRPH_Y_END + o, rd->height);
	wr32(rd, GRPH_PITCH + o, rd->pitch / 4);
	wr32(rd, DESKTOP_HEIGHT + o, rd->height);
	wr32(rd, VIEWPORT_START + o, 0);
	wr32(rd, VIEWPORT_SIZE + o, rd->width << 16 |
	    ((rd->height + 1) & ~1u));
	wr32(rd, EXT_OVERSCAN_LEFT_RIGHT + o, 0);
	wr32(rd, EXT_OVERSCAN_TOP_BOTTOM + o, 0);
	wr32(rd, SCL_BYPASS_CONTROL + o, 0);
	wr32(rd, SCL_SCALER_ENABLE + o, 0);
	wr32(rd, SCL_TAP_CONTROL + o, 0);
	wr32(rd, SCL_AUTOMATIC_MODE_CONTROL + o, 0);
	wr32(rd, SCL_F_SHARP_CONTROL + o, 0);
	wr32(rd, GRPH_PRIMARY_SURFACE_ADDRESS_HIGH + o, (uint32_t)(a >> 32));
	wr32(rd, GRPH_PRIMARY_SURFACE_ADDRESS + o, (uint32_t)a);
	lock(rd, o, 0);
}

/*
 * All of the line buffer, and as many buffers for the reads, as Linux gives a
 * controller that shares them with no other (dce6_line_buffer_adjust).  Only on
 * request: a small frame gets along with what the firmware set, and whether a
 * large one does, the panel tells.
 */
void
radeon_native_buffers(struct radeon *rd)
{
	uint32_t o = rd->crtc[rd->cur].off;

	if (rd->crtc[rd->cur ^ 1].on) {
		radeon_say("the line buffer is shared with another screen\n");
		return;
	}
	set_dmif(rd, rd->cur, 2);
	lock(rd, o, 1);
	wr32(rd, DC_LB_MEMORY_SPLIT + o, DC_LB_MEMORY_WHOLE);
	lock(rd, o, 0);
}

/* For a photograph of a screen that is not right. */
void
radeon_say_scaler(const struct radeon *rd, const char *when)
{
	uint32_t o = rd->crtc[rd->cur].off;

	radeon_say("%s: scaler %x taps %x auto %x sharp %x bypass %x ratio "
	    "%x/%x buffer %x/%x/%x\n", when, rd32(rd, SCL_SCALER_ENABLE + o),
	    rd32(rd, SCL_TAP_CONTROL + o),
	    rd32(rd, SCL_AUTOMATIC_MODE_CONTROL + o),
	    rd32(rd, SCL_F_SHARP_CONTROL + o),
	    rd32(rd, SCL_BYPASS_CONTROL + o),
	    rd32(rd, SCL_HORZ_FILTER_SCALE_RATIO + o),
	    rd32(rd, SCL_VERT_FILTER_SCALE_RATIO + o),
	    rd32(rd, DC_LB_MEMORY_SPLIT + o), rd32(rd, DC_LB_MEM_SIZE + o),
	    rd32(rd, DMIF_BUFFER_CONTROL(rd->cur)));
}
