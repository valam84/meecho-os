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
	uint32_t hactive, vactive;	/* what the panel is sent */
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

	/* The frames radeon_room() makes room for: the loader's size, or the
	 * panel's (radeon_want_native). */
	uint32_t width, height, pitch;	/* pixels, pixels, bytes */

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

/* radeon_pci.c: the way to the card.  "irq" may be NULL. */
int radeon_open(struct radeon *rd, int *irq);
void radeon_bus_master(int on);		/* to send an MSI */
void radeon_close(void);

/* radeon_probe.c: reads only. */
int radeon_look(struct radeon *rd);
void radeon_report(struct radeon *rd);

/* radeon_flip.c */
const char *radeon_room(struct radeon *rd);	/* NULL, or what is wrong */
void radeon_hdp_flush(struct radeon *rd);
void radeon_flip(struct radeon *rd, uint64_t vram_off);
int radeon_flip_wait(struct radeon *rd, uint32_t timeout);
void radeon_flip_test(struct radeon *rd, unsigned seconds);

/* radeon_mode.c: the firmware's registers, kept to be put back. */
#define RADEON_KEPT	40
struct radeon_home {
	uint32_t magic;
	uint32_t off;			/* of the display controller */
	uint32_t crtc;			/* and which one that is */
	uint32_t r[RADEON_KEPT];
};
void radeon_keep(const struct radeon *rd, struct radeon_home *h);
int radeon_restore(struct radeon *rd, const struct radeon_home *h);
void radeon_want_native(struct radeon *rd);
void radeon_native(struct radeon *rd, uint64_t vram_off);
void radeon_native_buffers(struct radeon *rd);
void radeon_say_scaler(const struct radeon *rd, const char *when);

/* radeon_show.c: frames drawn in ordinary memory, shown without a tear. */
#define RADEON_RECTS	32
struct radeon_area {			/* what a frame has not got yet */
	unsigned n;			/* above RADEON_RECTS: all of it */
	struct { uint32_t x0, x1, y0, y1; } r[RADEON_RECTS];
};
struct radeon_show {
	const uint8_t *src;		/* what is drawn into */
	int front;			/* the frame on the screen */
	int flipping;			/* the other one is on its way */
	int queued;			/* and src has another after it */
	uint64_t flip_seq, next_seq;
	uint64_t seq, time;		/* of the last one shown */
	struct radeon_area need[2];	/* what each frame lacks of them */
	struct radeon_area next;	/* what is new in the one queued */
	int dma, moving;		/* use the engine; it is copying */
	uint32_t dmas;
	uint32_t flips, worst;		/* microseconds of a copy */
	uint64_t pixels;
};
#define RADEON_SHOWN	0x1		/* a new frame is on the screen */
#define RADEON_FREE	0x2		/* src may be drawn into again */
void radeon_show_init(struct radeon *rd, struct radeon_show *s,
	const uint8_t *src);
void radeon_area_add(const struct radeon *rd, struct radeon_area *a,
	int64_t x, int64_t y, uint64_t w, uint64_t h);
void radeon_area_all(struct radeon_area *a);
int radeon_present(struct radeon *rd, struct radeon_show *s,
	const struct radeon_area *a, uint64_t seq);
int radeon_progress(struct radeon *rd, struct radeon_show *s);
void radeon_show_rest(struct radeon *rd, struct radeon_show *s);
void radeon_direct(struct radeon *rd, struct radeon_show *s,
	const struct radeon_area *a);

/* radeon_dma.c */
int radeon_dma_start(struct radeon *rd);
void radeon_dma_stop(void);
void radeon_dma_rows(struct radeon *rd, int to, uint32_t y0, uint32_t y1);
int radeon_dma_wait(void);
void radeon_dma_test(struct radeon *rd);

/* radeon_irq.c */
void radeon_irq_start(struct radeon *rd, int msi);
unsigned radeon_irq_take(struct radeon *rd);	/* frame starts reported */
void radeon_irq_stop(struct radeon *rd);

#endif /* _RADEON_H */
