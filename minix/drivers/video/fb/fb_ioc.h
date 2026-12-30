/*
 * The requests of the frame buffer driver beyond <minix/fb.h>, on AArch64
 * and x86_64.  The first is to hand over the tail of its journal, with the state of the display.
 *
 * Why it exists: on the target board the console is the only place a
 * driver's messages go, and at 1.5 Mbaud through the USB bridge it loses
 * characters in the middle of lines - and a register dump against the
 * reference is exactly the kind of output that cannot be reconstructed from
 * what is left.  So the journal is kept in memory as well and this copies
 * it out, for port/test/fb/fblog.c to print over ssh.  The same shape as
 * the SD driver's SDMMC_IOC_LOG (storage/mmc/sdmmc_ioc.h), for the same
 * reason; the size is bounded by the twelve bits MINIX keeps for the length
 * of an ioctl argument.
 *
 * Asking also re-reads the live state - is a monitor plugged in, is the PHY
 * locked, is the display controller scanning - and adds a line for it, so
 * that "plug the monitor in, then ask" works without a reboot.
 */

#ifndef _FB_IOC_H
#define _FB_IOC_H

#include <sys/ioccom.h>
#include <stdint.h>

struct fb_logdump {
	uint64_t	total;		/* bytes ever written to the journal */
	uint32_t	len;		/* bytes of text below, oldest first */
	char		text[4072];
};

typedef char fb_logdump_fits[(sizeof(struct fb_logdump) <= 4095) ? 1 : -1];

#define FBIOC_LOG	_IOR('V', 0x40, struct fb_logdump)

/*
 * The frame for a compositor (stage 11.4): the scanout buffers, mapped into
 * the caller, and the request that shows one of them.
 *
 * FBIOC_MAP maps every scanout buffer the driver has into the process that
 * asks - the display controller fetches them by physical address, so they
 * are the driver's physically contiguous memory, shared through VM - and
 * makes that process the owner of the screen until its last close of the
 * device.  Buffer 0 is the one the console draws into while nobody owns
 * the screen.  The format is XRGB8888, little-endian (the word is
 * 0x00RRGGBB), DRM's fourcc 'XR24'.
 *
 * FBIOC_FLIP shows buffer "buf": its lines are cleaned out of the
 * processor's caches (the controller reads behind them), and its address
 * goes into the window, taken at the next frame start.  With three buffers
 * the call returns at once, after waiting only for the previous FLIP to have
 * been taken: the buffer shown before stays on the screen until the next
 * frame start, and the one to draw into next is the one shown two FLIPs ago
 * - (shown + 1) % 3, cycling.  With two, it returns once "buf" is on the
 * screen, so the other may be drawn into.  Rows y0..y1-1 only are cleaned
 * if y1 > y0: damage.
 *
 * FB_FLIP_GPU in flags: a device drew the buffer, not a processor - the
 * GPU, given the buffers by the mali service (stage 11.7, meecho_drm.h) -
 * so nothing of it is in a processor's cache to clean, and nothing is
 * cleaned.  The driver drops what its caches may hold of such a buffer
 * before it reads it itself (read(2)) and when the screen is given back.
 *
 * The buffers' physical addresses are published in DS (fb.scanout.n,
 * fb.scanout.size, fb.scanout.N, meecho_drm.h): the GPU service takes
 * only those pages for a frame.
 */
#define FB_MAX_BUFFERS	3
#define FB_FORMAT_XRGB8888	0x34325258u	/* fourcc 'XR24' */
#define FB_FLIP_GPU		0x1

struct fb_map {
	uint32_t	width, height;	/* pixels */
	uint32_t	stride;		/* bytes from one row to the next */
	uint32_t	format;		/* FB_FORMAT_* */
	uint32_t	size;		/* bytes of one buffer */
	uint32_t	nbuf;		/* buffers below */
	uint32_t	shown;		/* the one on the screen now */
	uint32_t	_pad;
	uint64_t	addr[FB_MAX_BUFFERS];	/* in the caller */
};

struct fb_flip {
	uint32_t	buf;
	uint32_t	y0, y1;		/* rows drawn since its last showing */
	uint32_t	flags;		/* FB_FLIP_* */
};

#define FBIOC_MAP	_IOR('V', 0x41, struct fb_map)
#define FBIOC_FLIP	_IOW('V', 0x42, struct fb_flip)

/*
 * The mode, changed while a compositor runs.
 *
 * FBIOC_MODES lists the modes there are to choose from - the monitor's own
 * (EDID, its CEA-861 extension included) that this driver makes, or the
 * virtual display's - and which one is on the screen.
 *
 * FBIOC_SETMODE takes one of them: width and height, and the rate nearest
 * to hz (0: nearest to 60).  The scanout buffers do not change - they are
 * made for the largest mode of the list - so a compositor's mapping of them
 * stays good; the geometry does, and comes back here.  The buffer on the
 * screen is cleared to black before the controller and the encoder are set
 * for the new mode, and the next FLIP shows the new picture.  Only the
 * owner of the screen may ask, or anybody while nobody owns it (then the
 * console takes the new size).  A mode not in the list is EINVAL; one the
 * hardware did not take is EIO, with the old mode back on the screen.
 */
#define FB_MAX_MODES	32

struct fb_modeinfo {
	uint32_t	width, height;	/* pixels */
	uint32_t	hz;		/* frames a second, rounded */
	uint32_t	khz;		/* pixel clock */
};

/*
 * A monitor plugged in after bring-up is the driver's to notice (it
 * watches the hot plug line) and to read; the mode is then the driver's
 * to change only while nobody owns the screen.  The owner, a compositor,
 * is told by "generation", which counts the monitors that have come since
 * bring-up: when it moves, "preferred" is the mode the driver would have
 * taken - the monitor's preferred, fbmode=, or the largest it makes - and
 * the compositor asks for it with FBIOC_SETMODE, so that its frames and
 * the screen change size together.
 */
struct fb_modes {
	uint32_t	n;		/* modes below */
	uint32_t	current;	/* the one on the screen; n if none is */
	uint32_t	preferred;	/* the one the driver would choose; n */
	uint32_t	generation;	/* monitors come since bring-up */
	struct fb_modeinfo mode[FB_MAX_MODES];
};

struct fb_setmode {
	uint32_t	width, height;	/* in: asked for; out: taken */
	uint32_t	hz;		/* in: 0 for 60; out: taken */
	uint32_t	stride;		/* out: bytes from one row to the next */
};

typedef char fb_modes_fits[(sizeof(struct fb_modes) <= 4095) ? 1 : -1];

#define FBIOC_MODES	_IOR('V', 0x43, struct fb_modes)
#define FBIOC_SETMODE	_IOWR('V', 0x44, struct fb_setmode)

/*
 * The virtual display only (virtual=1, QEMU), for the stands: a monitor
 * taken out (0), or plugged in - the four-mode one the display starts with
 * (1), or one that has 1024x768 and 800x600 only (2).  What the driver does
 * about it from there is what it does about a real one on the HDMI port:
 * the same tick, the same reading of the list, the same choice.  ENOTTY on
 * real hardware.
 */
#define FB_VPLUG_NONE	0
#define FB_VPLUG_WIDE	1
#define FB_VPLUG_SMALL	2
#define FBIOC_VPLUG	_IOW('V', 0x45, uint32_t)

/*
 * The cursor (stage 11.7): a small picture the display controller lays over
 * the frame by itself - a window of its own with per-pixel alpha (Esmart0 on
 * the RK3566) - so that moving the pointer is a few registers, not a frame
 * drawn, copied, cleaned out of the cache and shown.
 *
 * FBIOC_CURSOR_MAP maps the cursor's image buffers into the owner of the
 * screen (FBIOC_MAP first, or EPERM): nbuf buffers of max_w x max_h pixels,
 * stride bytes a row, ARGB8888 premultiplied - the word is 0xAARRGGBB with
 * the colour already multiplied by the alpha, as pixman and wlroots draw.
 * ENODEV: this display has no window for a cursor, and the compositor draws
 * it into its frames itself.
 *
 * FBIOC_CURSOR shows the top-left w x h of buffer "buf" with its top-left
 * corner at (x, y) on the screen - partly or wholly off the screen is fine,
 * the driver shows what is on it - or hides the cursor (FB_CURSOR_SHOW
 * clear).  FB_CURSOR_IMAGE says the buffer was drawn into since it was last
 * named: the driver cleans it out of the cache, as FBIOC_FLIP does a frame.
 * The controller takes the change at its next frame start; nothing waits
 * for it.  The buffer named before is still read until then, so a new
 * picture goes into the other one.
 *
 * read(2) of the device shows the cursor too, blended over the frame as the
 * controller blends it: it answers what is on the screen, and the virtual
 * display (no controller at all) has its cursor there only.  The cursor goes
 * when the owner closes the device.
 */
#define FB_CURSOR_MAX		64
#define FB_CURSOR_BUFFERS	2
#define FB_FORMAT_ARGB8888	0x34325241u	/* fourcc 'AR24', premultiplied */

struct fb_cursor_map {
	uint32_t	max_w, max_h;	/* pixels */
	uint32_t	stride;		/* bytes from one row to the next */
	uint32_t	format;		/* FB_FORMAT_ARGB8888 */
	uint32_t	nbuf;		/* buffers below */
	uint32_t	_pad;
	uint64_t	addr[FB_CURSOR_BUFFERS];	/* in the caller */
};

#define FB_CURSOR_SHOW		0x1	/* else hidden */
#define FB_CURSOR_IMAGE		0x2	/* "buf" was drawn into */

struct fb_cursor {
	uint32_t	flags;
	uint32_t	buf;
	uint32_t	w, h;		/* of the picture in "buf" */
	int32_t		x, y;		/* its top-left corner on the screen */
};

#define FBIOC_CURSOR_MAP	_IOR('V', 0x46, struct fb_cursor_map)
#define FBIOC_CURSOR		_IOW('V', 0x47, struct fb_cursor)

/*
 * One frame, shown by its changes: the interface of the display server
 * (minix/rust/displayd), the same for every driver of a screen - this one,
 * and one that knows the graphics hardware.  FBIOC_MAP and FBIOC_FLIP above
 * give out the buffers the screen itself is fed from; here the server draws
 * into one frame in ordinary memory and says which rectangles of it are new,
 * and how they reach the screen is the driver's affair.
 *
 * FBIOC_ATTACH maps the frame - XRGB8888, its memory the driver's - into the
 * process that asks, which owns the screen until its last close of the
 * device.  EBUSY while another process does.  ENOTTY: this driver has no
 * such interface.
 *
 * FBIOC_PRESENT shows the frame as it is now.  The rectangles are what was
 * drawn since the last one; n of 0, or above FB_MAX_RECTS, is all of it.
 * They are copied and clipped to the frame, so a wrong one harms nobody.
 * The call never waits for the screen.  From it until the device is ready
 * for writing (select, poll) the frame is the driver's, and must not be
 * drawn into; another PRESENT before that is EAGAIN.
 *
 * FBIOC_SHOWN tells of the last frame that has reached the screen: its seq,
 * when that was, and how long a frame lasts.  "now" is the driver's clock at
 * the answer; both times are CLOCK_MONOTONIC in microseconds.  The device is
 * ready for reading when a frame newer than the last answer has been shown.
 */
#define FB_CAP_VSYNC	0x1	/* frames change between two refreshes: no tear,
				 * and SHOWN tells when it was */
#define FB_CAP_CURSOR	0x2	/* FBIOC_CURSOR_MAP and FBIOC_CURSOR work */

struct fb_attach {
	uint64_t	addr;		/* the frame, in the caller */
	uint32_t	width, height;	/* pixels */
	uint32_t	stride;		/* bytes from one row to the next */
	uint32_t	format;		/* FB_FORMAT_XRGB8888 */
	uint32_t	refresh;	/* thousandths of a hertz; 0: not known */
	uint32_t	caps;		/* FB_CAP_* */
};

struct fb_rect {
	int32_t		x, y;
	uint32_t	w, h;
};

#define FB_MAX_RECTS	32

struct fb_present {
	uint64_t	seq;		/* the caller's, growing */
	uint32_t	n;		/* rectangles below */
	uint32_t	flags;		/* 0 */
	struct fb_rect	rect[FB_MAX_RECTS];
};

struct fb_shown {
	uint64_t	seq;		/* 0: none yet */
	uint64_t	time;		/* when it was shown */
	uint64_t	now;
	uint32_t	period;		/* microseconds of a frame; 0: unknown */
	uint32_t	_pad;
};

#define FBIOC_ATTACH	_IOR('V', 0x48, struct fb_attach)
#define FBIOC_PRESENT	_IOW('V', 0x49, struct fb_present)
#define FBIOC_SHOWN	_IOR('V', 0x4a, struct fb_shown)

#endif /* _FB_IOC_H */
