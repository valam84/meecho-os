#ifndef _KERNEL_FBCON_H
#define _KERNEL_FBCON_H

/*
 * fbcon.c - the kernel's console on a frame buffer the loader left running.
 * Which one it is and where the kernel sees it is the architecture's to say:
 * arch/aarch64/fbcon_fdt.c reads it from the device tree,
 * arch/x86_64/fbcon_mb.c takes it from the boot loader.  Output goes there
 * as well as to the serial port; without a frame buffer it goes nowhere.
 */
enum fb_format { FB_NONE, FB_XRGB8888, FB_XBGR8888, FB_RGB888, FB_RGB565 };

struct fbcon_desc {
	unsigned width, height;		/* pixels */
	unsigned stride;		/* bytes per line */
	unsigned scale;			/* the font this many times its size */
	enum fb_format format;
};

/*
 * The address of the first pixel's page, and the pixel's offset in it.  The
 * base may be rewritten at any time: it is when the MMU or the kernel's own
 * page tables take over.
 */
extern vir_bytes fbcon_base;
extern vir_bytes fbcon_offset;

unsigned fbcon_bytes(enum fb_format format);	/* per pixel */

/* Clear the screen and start drawing; the two addresses are already set. */
void fbcon_start(const struct fbcon_desc *d);

void fbcon_putc(char c);

int fbcon_present(void);			/* is there a screen? */

/*
 * fbcon_owned(1): a driver has taken the frame buffer (SYS_DIAGCTL,
 * DIAGCTL_CODE_SCREEN) - stop drawing on it; 0: draw again.  A panic
 * draws regardless, since the driver may be what died.
 */
void fbcon_owned(int owned);

#endif /* _KERNEL_FBCON_H */
