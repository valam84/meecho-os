/*
 * The kernel's console on a frame buffer someone else set up.
 *
 * A machine may hand over with its display already running: the Mi Pad 4's
 * boot loader leaves the panel lit with the splash screen, and a PC's
 * firmware leaves a picture on the monitor. On both the frame buffer is the
 * only place the kernel can say anything at all - the one has its UART on
 * test pads under the back cover, the other has no serial port - and it has
 * to be able to before any driver exists: the same as the serial console, and
 * next to it rather than instead of it.
 *
 * Nothing about the display hardware is touched. Whoever lit the screen keeps
 * it lit; this only writes pixels into the memory being shown. Finding that
 * memory and mapping it is the architecture's (see fbcon.h); a machine
 * without any gets no frame buffer console and loses nothing.
 *
 * The memory is mapped so that a store reaches the display without cache
 * maintenance. That makes reads slow, so nothing is ever read back: the
 * screen does not scroll, it wraps - the line after the last is the first one
 * again, and the line the cursor moves onto is cleared, so the newest line
 * always sits above a blank one.
 *
 * The font is Spleen 8x16 (Frederic Cambus, BSD 2-clause), the same copy from
 * sys/dev/wsfont the fb driver uses. On a dense panel it is drawn doubled.
 */

#include <string.h>
#include <sys/types.h>
#include <minix/type.h>
#include "kernel/kernel.h"
#include "fbcon.h"

/* What NetBSD's <dev/wscons/wsconsio.h> says of a font, as far as needed. */
#define WSDISPLAY_FONTENC_ISO	0
#define WSDISPLAY_FONTORDER_L2R	1
struct wsdisplay_font {
	const char *name;
	int firstchar, numchars, encoding;
	u_int fontwidth, fontheight, stride;
	int bitorder, byteorder;
	void *data;
};
#include <spleen8x16.h>

#define FONT_W		8
#define FONT_H		16

/* Colours as 8-bit channels; packed per format by pixel(). */
#define FG_R	0xd8
#define FG_G	0xd8
#define FG_B	0xd0
#define BG_R	0x10
#define BG_G	0x14
#define BG_B	0x1c

static struct {
	unsigned width, height, stride, bpp;
	enum fb_format format;
	unsigned scale;		/* font drawn this many times its size */
	unsigned cols, rows;
	unsigned col, row;
	u32_t fg, bg;
	int owned;		/* a driver draws here now (fbcon_owned()) */
} fb;

vir_bytes fbcon_base;
vir_bytes fbcon_offset;

/*===========================================================================*
 *				pixel					     *
 *===========================================================================*/
static u32_t
pixel(unsigned r, unsigned g, unsigned b)
{
	switch (fb.format) {
	case FB_XRGB8888:
	case FB_RGB888:
		return 0xff000000u | r << 16 | g << 8 | b;
	case FB_XBGR8888:
		return 0xff000000u | b << 16 | g << 8 | r;
	case FB_RGB565:
		return (r >> 3) << 11 | (g >> 2) << 5 | b >> 3;
	default:
		return 0;
	}
}

/*===========================================================================*
 *				put_px					     *
 *===========================================================================*/
static void
put_px(vir_bytes line, unsigned x, u32_t v)
{
	volatile u8_t *p;

	switch (fb.bpp) {
	case 4:
		((volatile u32_t *)line)[x] = v;
		break;
	case 3:
		p = (volatile u8_t *)line + 3 * x;
		p[0] = (u8_t)v;
		p[1] = (u8_t)(v >> 8);
		p[2] = (u8_t)(v >> 16);
		break;
	default:
		((volatile u16_t *)line)[x] = (u16_t)v;
	}
}

/*===========================================================================*
 *				fill_rows				     *
 *===========================================================================*/
/* Paint text rows [first, first + n) with the background. */
static void
fill_rows(unsigned first, unsigned n)
{
	unsigned y, x, y0 = first * FONT_H * fb.scale;
	unsigned y1 = (first + n) * FONT_H * fb.scale;

	if (y1 > fb.height)
		y1 = fb.height;
	for (y = y0; y < y1; y++) {
		vir_bytes line = fbcon_base + fbcon_offset + (vir_bytes)y * fb.stride;

		for (x = 0; x < fb.width; x++)
			put_px(line, x, fb.bg);
	}
}

/*===========================================================================*
 *				draw_char				     *
 *===========================================================================*/
static void
draw_char(unsigned col, unsigned row, unsigned char c)
{
	const u_char *glyph;
	unsigned gy, gx, sy, sx;
	unsigned x0 = col * FONT_W * fb.scale, y0 = row * FONT_H * fb.scale;

	if (c < spleen8x16.firstchar ||
	    c >= spleen8x16.firstchar + spleen8x16.numchars)
		c = '?';
	/*
	 * spleen8x16_data by name, not spleen8x16.data: that is a pointer in
	 * .data, and it holds the upper-half address, which is no address at
	 * all before the MMU is on - and the first characters are drawn then.
	 * The array named directly is reached PC-relatively, right either way.
	 */
	glyph = spleen8x16_data + (c - spleen8x16.firstchar) * FONT_H;

	for (gy = 0; gy < FONT_H; gy++) {
		unsigned bits = glyph[gy];

		for (sy = 0; sy < fb.scale; sy++) {
			vir_bytes line = fbcon_base + fbcon_offset +
			    (vir_bytes)(y0 + gy * fb.scale + sy) * fb.stride;

			for (gx = 0; gx < FONT_W; gx++) {
				u32_t v = (bits & (0x80 >> gx)) ? fb.fg : fb.bg;

				for (sx = 0; sx < fb.scale; sx++)
					put_px(line, x0 + gx * fb.scale + sx,
					    v);
			}
		}
	}
}

/*===========================================================================*
 *				new_line				     *
 *===========================================================================*/
static void
new_line(void)
{
	fb.col = 0;
	if (++fb.row == fb.rows)
		fb.row = 0;
	/* Clear the line we land on, so the newest text sits above a gap. */
	fill_rows(fb.row, 1);
}

/*===========================================================================*
 *				fbcon_bytes				     *
 *===========================================================================*/
unsigned
fbcon_bytes(enum fb_format format)
{
	return format == FB_RGB565 ? 2 : format == FB_RGB888 ? 3 : 4;
}

/*===========================================================================*
 *				fbcon_start				     *
 *===========================================================================*/
void
fbcon_start(const struct fbcon_desc *d)
{
	fb.cols = d->width / (FONT_W * d->scale);
	fb.rows = d->height / (FONT_H * d->scale);
	if (fb.cols == 0 || fb.rows == 0)
		return;

	fb.bpp = fbcon_bytes(d->format);
	fb.format = d->format;
	fb.width = d->width;
	fb.height = d->height;
	fb.stride = d->stride;
	fb.scale = d->scale;
	fb.fg = pixel(FG_R, FG_G, FG_B);
	fb.bg = pixel(BG_R, BG_G, BG_B);
	fill_rows(0, fb.rows + 1);	/* and what is left below them */
	fb.col = fb.row = 0;
}

/*===========================================================================*
 *				fbcon_present				     *
 *===========================================================================*/
int
fbcon_present(void)
{
	return fb.format != FB_NONE;
}

/*===========================================================================*
 *				fbcon_owned				     *
 *===========================================================================*/
void
fbcon_owned(int owned)
{
	/*
	 * Given back: start on a cleared line where the driver's picture
	 * leaves off, which is anywhere - the row this console last wrote is
	 * as good as any.
	 */
	if (fb.owned && !owned && fb.format != FB_NONE)
		fill_rows(fb.row, 1);
	fb.owned = owned;
}

/*===========================================================================*
 *				fbcon_putc				     *
 *===========================================================================*/
void
fbcon_putc(char ch)
{
	unsigned char c = (unsigned char)ch;

	if (fb.format == FB_NONE)
		return;

	/*
	 * A driver has the screen and draws the console better (scrolling,
	 * colour, a keyboard).  Except on a panic: the driver may be what
	 * died, and the last words matter more than its picture.
	 */
	if (fb.owned && !kinfo.minix_panicing)	/* set only by panic() */
		return;

	switch (c) {
	case '\n':
		new_line();
		return;
	case '\r':
		fb.col = 0;
		return;
	case '\b':
		if (fb.col > 0)
			fb.col--;
		return;
	case '\t':
		do
			fbcon_putc(' ');
		while (fb.col % 8 != 0);
		return;
	}

	if (c < ' ')
		return;

	if (fb.col == fb.cols)
		new_line();
	draw_char(fb.col++, fb.row, c);
}
