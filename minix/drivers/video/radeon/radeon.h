#ifndef _RADEON_H
#define _RADEON_H

#include <stddef.h>
#include <stdint.h>

#include "radeon_regs.h"

#define RADEON_CRTCS	6
#define RADEON_RING	65536		/* room for the rings, before the frames */

/* What a display controller was doing when it was looked at. */
struct radeon_crtc {
	uint32_t off;			/* of its registers from the first's */
	int on;
	uint32_t htotal, vtotal;	/* a frame, blanking included */
	uint32_t vactive;
	uint32_t grph, ctl, swap, scaler, view, update;
	uint32_t pitch;			/* pixels */
	uint32_t xend, yend;
	uint64_t surf;			/* address the way the GPU sees it */
};

struct radeon {
	volatile uint8_t *regs;		/* BAR 2 */
	uint64_t vram_bar, vram_bar_size;	/* BAR 0 */

	/* The frame the boot loader handed over; addr 0 is none. */
	uint64_t scr_addr;
	uint32_t scr_width, scr_height, scr_pitch, scr_bpp;

	uint64_t vram_start;		/* of video memory, for the GPU */
	uint64_t vram_size;
	struct radeon_crtc crtc[RADEON_CRTCS];
	int cur;			/* the controller with the loader's frame */
	uint32_t mhz;			/* its frames, in 1/1000 per second */

	/* radeon_room(): free video memory, and the processor's view of it. */
	uint32_t room, frame_size;	/* offset in VRAM; bytes of a frame */
	volatile uint8_t *mem;		/* the rings, then two frames */
};

#ifdef RADEON_STAND			/* the chip is port/test/radeon/model.c */
uint32_t rd32(const struct radeon *rd, uint32_t reg);
void wr32(struct radeon *rd, uint32_t reg, uint32_t v);
#else
static inline uint32_t
rd32(const struct radeon *rd, uint32_t reg)
{
	return *(volatile uint32_t *)(rd->regs + reg);
}

static inline void
wr32(struct radeon *rd, uint32_t reg, uint32_t v)
{
	*(volatile uint32_t *)(rd->regs + reg) = v;
}
#endif

/* radeon.c; the test bench has its own. */
uint64_t radeon_now(void);		/* microseconds */
volatile void *radeon_map_vram(struct radeon *rd, uint32_t off, size_t size);
void radeon_say(const char *fmt, ...) __attribute__((__format__(__printf__, 1, 2)));

/* radeon_probe.c: reads only. */
int radeon_look(struct radeon *rd);
void radeon_report(struct radeon *rd);

/* radeon_flip.c */
const char *radeon_room(struct radeon *rd);	/* NULL, or what is wrong */
void radeon_hdp_flush(struct radeon *rd);
void radeon_flip(struct radeon *rd, uint64_t vram_off);
int radeon_flip_wait(struct radeon *rd, uint32_t timeout);
void radeon_flip_test(struct radeon *rd, unsigned seconds);

/* radeon_dma.c */
void radeon_dma_test(struct radeon *rd);

/* radeon_irq.c */
void radeon_irq_start(struct radeon *rd, int msi);
unsigned radeon_irq_take(struct radeon *rd);	/* frame starts reported */
void radeon_irq_stop(struct radeon *rd);

#endif /* _RADEON_H */
