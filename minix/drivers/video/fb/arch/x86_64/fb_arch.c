/*
 * The frame buffer of a PC: the one its firmware made - GOP on UEFI, VBE on
 * BIOS - and the boot loader handed to the kernel.  No graphics hardware is
 * touched, because every machine has a different one and all of them have
 * this; so there is one mode, the one the machine started in, no waiting for
 * a frame start and no cursor window.
 *
 * Everybody draws into ordinary memory: the console into buffer 0, a
 * compositor into its three (fb_ioc.h).  Showing a buffer copies it to the
 * screen's memory, which is mapped write-combining: fast to write in long
 * runs, very slow to read.  So the driver keeps a copy of what the screen
 * shows, compares each row with it, and writes only the run of pixels that
 * changed.  A display server gives rectangles of one frame instead
 * (FBIOC_ATTACH).  The buffers are XRGB8888 whatever the screen's own format is.
 *
 * RS lets this driver map the screen's memory by the "simple-framebuffer"
 * line of its entry in system.conf, the name AArch64 device trees have for
 * the same thing.
 */

#include <minix/chardriver.h>
#include <minix/drivers.h>
#include <minix/fb.h>
#include <minix/minlib.h>
#include <minix/param.h>
#include <minix/sysutil.h>
#include <minix/vm.h>

#include <sys/ioctl.h>
#include <sys/mman.h>

#include <machine/multiboot.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dev/videomode/videomode.h>
#include <dev/videomode/edidvar.h>

#include "fb.h"
#include "fbcon.h"
#include "fb_ioc.h"

#define REFRESH		60	/* what the rate is said to be; nobody knows */

static int status;		/* 0 not yet, 1 up, -1 failed */

/* The screen. */
static struct multiboot_info scr;
static volatile uint8_t *scr_mem;
static unsigned scr_bytes;	/* per pixel */

/* The buffers and the copy of what the screen shows, all the same shape. */
static unsigned width, height, stride;
static size_t buf_size;
static uint32_t *buf[FB_MAX_BUFFERS];
static uint32_t *shadow;
static int nbuf;
static int shown;		/* the buffer on the screen */
static endpoint_t owner = NONE;	/* the process that mapped the buffers */

/* FBIOC_ATTACH: the owner draws into one buffer, the last. */
#define ATTACH_BUF	(FB_MAX_BUFFERS - 1)
static int attached;
static struct fb_shown last;	/* the last frame shown */
static uint64_t told;		/* the one the owner has been told of */
static endpoint_t selector = NONE;	/* waits for the next */

/*
 * For each buffer, the rows in which the screen has changed since that
 * buffer was last on it: they are copied when it is shown again, besides
 * those that were drawn.
 */
static struct { unsigned lo, hi; } stale[FB_MAX_BUFFERS];	/* [lo, hi) */

static void
span_add(int b, unsigned lo, unsigned hi)
{
	if (lo >= hi)
		return;
	if (stale[b].lo >= stale[b].hi) {
		stale[b].lo = lo;
		stale[b].hi = hi;
		return;
	}
	stale[b].lo = MIN(stale[b].lo, lo);
	stale[b].hi = MAX(stale[b].hi, hi);
}

/* Pixels x0..x1-1 of a row to the screen, in the screen's format. */
static void
put_run(const uint32_t *src, unsigned y, unsigned x0, unsigned x1)
{
	volatile uint8_t *dst = scr_mem + (size_t)y * scr.mi_fb_pitch +
	    (size_t)x0 * scr_bytes;
	unsigned x = x0;
	uint32_t v;

	switch (scr_bytes) {
	case 4:
		if (scr.mi_fb_red_pos != 16) {		/* red and blue change */
			for (; x < x1; x++, dst += 4) {
				v = src[x];
				*(volatile uint32_t *)dst = (v & 0xff00) |
				    (v >> 16 & 0xff) | (v & 0xff) << 16;
			}
			break;
		}
		if ((x & 1) && x < x1) {
			*(volatile uint32_t *)dst = src[x++];
			dst += 4;
		}
		for (; x + 2 <= x1; x += 2, dst += 8)
			*(volatile uint64_t *)dst =
			    (uint64_t)src[x + 1] << 32 | src[x];
		if (x < x1)
			*(volatile uint32_t *)dst = src[x];
		break;
	case 3:
		for (; x < x1; x++, dst += 3) {
			dst[0] = (uint8_t)src[x];
			dst[1] = (uint8_t)(src[x] >> 8);
			dst[2] = (uint8_t)(src[x] >> 16);
		}
		break;
	case 2:
		for (; x < x1; x++, dst += 2) {
			v = src[x];
			*(volatile uint16_t *)dst = (uint16_t)
			    ((v >> 8 & 0xf800) | (v >> 5 & 0x07e0) |
			    (v >> 3 & 0x001f));
		}
		break;
	}
}

/*
 * Pixels x0..x1-1 of rows y0..y1-1 of a buffer to the screen: what differs
 * from it.
 */
static void
copy_rect(int b, unsigned x0, unsigned x1, unsigned y0, unsigned y1)
{
	const uint32_t *src;
	uint32_t *was;
	unsigned y, l, r, lo = height, hi = 0;
	int c;

	for (y = y0; y < y1; y++) {
		src = buf[b] + (size_t)y * width;
		was = shadow + (size_t)y * width;
		if (memcmp(src + x0, was + x0, (x1 - x0) * sizeof(*src)) == 0)
			continue;
		/*
		 * The ends are looked for by the same buffer that may be
		 * drawn in already: the bounds hold whatever is found there.
		 */
		for (l = x0; l < x1 && src[l] == was[l]; l++)
			;
		for (r = x1; r > l && src[r - 1] == was[r - 1]; r--)
			;
		memcpy(was + l, src + l, (r - l) * sizeof(*src));
		/* From the copy, which has to say what the screen got. */
		put_run(was, y, l, r);
		lo = MIN(lo, y);
		hi = y + 1;
	}
	/* Push out what the write-combining buffers still hold. */
	__asm__ volatile("sfence" : : : "memory");

	for (c = 0; c < FB_MAX_BUFFERS; c++)
		if (c != b)
			span_add(c, lo, hi);
}

static void
copy_rows(int b, unsigned y0, unsigned y1)
{
	copy_rect(b, 0, width, y0, y1);
}

static void
show(int b, unsigned y0, unsigned y1)
{
	if (y1 <= y0 || y1 > height) {
		y0 = 0;
		y1 = height;
	}
	span_add(b, y0, y1);
	copy_rows(b, stale[b].lo, stale[b].hi);
	stale[b].lo = stale[b].hi = 0;
	shown = b;
}

static uint32_t *
alloc_buffer(void)
{
	void *v;

	/* Every page at once: VM is to map them into another process. */
	v = mmap(NULL, buf_size, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE | MAP_PREALLOC, -1, 0);
	return v == MAP_FAILED ? NULL : v;
}

/* Whether put_run() can write the loader's format. */
static int
format_known(const struct multiboot_info *m)
{
	if (m->mi_fb_bpp == 16)
		return m->mi_fb_red_pos == 11 && m->mi_fb_green_pos == 5 &&
		    m->mi_fb_green_size == 6 && m->mi_fb_blue_pos == 0;
	if (m->mi_fb_red_size != 8 || m->mi_fb_green_size != 8 ||
	    m->mi_fb_blue_size != 8 || m->mi_fb_green_pos != 8)
		return FALSE;
	if (m->mi_fb_red_pos == 16 && m->mi_fb_blue_pos == 0)
		return m->mi_fb_bpp == 32 || m->mi_fb_bpp == 24;
	return m->mi_fb_red_pos == 0 && m->mi_fb_blue_pos == 16 &&
	    m->mi_fb_bpp == 32;
}

static int
bring_up(void)
{
	static struct kinfo kinfo;
	size_t size;
	void *v;
	int b, r;

	if ((r = sys_getkinfo(&kinfo)) != OK)
		return r;
	scr = kinfo.mbi;
	if (scr.mi_fb_addr == 0) {
		printf("fb: the boot loader gave no screen\n");
		return ENXIO;
	}
	scr_bytes = scr.mi_fb_bpp / 8;
	if (!format_known(&scr) || scr.mi_fb_width == 0 ||
	    scr.mi_fb_height == 0 ||
	    scr.mi_fb_pitch / scr_bytes < scr.mi_fb_width) {
		printf("fb: a %ux%u screen of %u bits, red at %u: not a "
		    "format this driver draws\n", scr.mi_fb_width,
		    scr.mi_fb_height, scr.mi_fb_bpp, scr.mi_fb_red_pos);
		return ENXIO;
	}

	width = scr.mi_fb_width;
	height = scr.mi_fb_height;
	stride = width * sizeof(uint32_t);
	buf_size = (size_t)stride * height;

	size = (size_t)scr.mi_fb_pitch * height;
	v = vm_map_phys_wc(SELF, (void *)(vir_bytes)scr.mi_fb_addr, size);
	if (v == MAP_FAILED) {
		printf("fb: cannot map the screen at 0x%lx\n",
		    (unsigned long)scr.mi_fb_addr);
		return EPERM;
	}
	scr_mem = v;

	if ((buf[0] = alloc_buffer()) == NULL ||
	    (shadow = alloc_buffer()) == NULL)
		return ENOMEM;
	nbuf = 1;

	/* Two writers on one screen would mix their text. */
	if ((r = sys_diagctl_screen(0)) != OK)
		printf("fb: the kernel would not give up the screen (%d)\n", r);

	/* Black on both sides, and with that the copy tells the truth. */
	for (b = 0; b < (int)height; b++)
		put_run(shadow, b, 0, width);

	printf("fb: the firmware's screen, %ux%u, %u bits, at 0x%lx\n", width,
	    height, scr.mi_fb_bpp, (unsigned long)scr.mi_fb_addr);
	return OK;
}

int
arch_fb_init(int minor, struct edid_info *UNUSED(info))
{
	if (minor != 0)
		return ENXIO;
	if (status == 0)
		status = (bring_up() == OK) ? 1 : -1;
	return status > 0 ? OK : ENXIO;
}

int
arch_get_device(int minor, struct device *dev)
{
	if (minor != 0 || status <= 0)
		return ENXIO;
	dev->dv_base = (vir_bytes)buf[shown];
	dev->dv_size = buf_size;
	return OK;
}

int
arch_get_varscreeninfo(int minor, struct fb_var_screeninfo *v)
{
	if (minor != 0 || status <= 0)
		return ENXIO;
	memset(v, 0, sizeof(*v));
	v->xres = v->xres_virtual = width;
	v->yres = v->yres_virtual = height;
	v->bits_per_pixel = 32;
	v->red.offset = 16;
	v->green.offset = 8;
	v->blue.offset = 0;
	v->red.length = v->green.length = v->blue.length = 8;
	v->transp.offset = 24;
	return OK;
}

int
arch_put_varscreeninfo(int minor, struct fb_var_screeninfo *v)
{
	if (minor != 0 || status <= 0)
		return ENXIO;
	/* The only mode there is may be asked for. */
	return v->xres == width && v->yres == height &&
	    v->bits_per_pixel == 32 && v->yoffset == 0 ? OK : EINVAL;
}

int
arch_get_fixscreeninfo(int minor, struct fb_fix_screeninfo *f)
{
	if (minor != 0 || status <= 0)
		return ENXIO;
	memset(f, 0, sizeof(*f));
	strlcpy(f->id, "firmware", sizeof(f->id));
	f->line_length = stride;
	return OK;
}

int
arch_pan_display(int minor, struct fb_var_screeninfo *v)
{
	if (minor != 0 || status <= 0)
		return ENXIO;
	return v->xoffset == 0 && v->yoffset == 0 ? OK : EINVAL;
}

void
arch_fb_flush(int minor, size_t off, size_t len)
{
	unsigned y0, y1;

	if (minor != 0 || status < 0 || nbuf == 0 || len == 0 ||
	    off >= buf_size)
		return;
	len = MIN(len, buf_size - off);
	y0 = (unsigned)(off / stride);
	y1 = (unsigned)((off + len + stride - 1) / stride);
	copy_rows(shown, y0, y1);
}

/* The screen's owner is gone: the console's buffer comes back. */
void
arch_fb_release(int minor)
{
	if (minor != 0 || status <= 0)
		return;
	owner = NONE;
	attached = FALSE;
	selector = NONE;
	if (shown != 0)
		show(0, 0, 0);
}

void
arch_fb_tick(int UNUSED(minor))
{
	/* Nothing tells this driver of a monitor coming or going. */
}

void
arch_fb_read_overlay(int UNUSED(minor), u64_t UNUSED(pos),
	size_t UNUSED(size), endpoint_t UNUSED(ep), cp_grant_id_t UNUSED(gid))
{
	/* Nothing lies over the frame. */
}

/* The first n buffers, all or as many as there is memory for. */
static int
need_buffers(int n)
{
	for (; nbuf < n; nbuf++)
		if ((buf[nbuf] = alloc_buffer()) == NULL)
			break;
	return nbuf;
}

/* FBIOC_MAP: the buffers into the asker, who owns the screen from now on. */
static int
do_map(endpoint_t ep, cp_grant_id_t gid, endpoint_t user_ep)
{
	struct fb_map m;
	void *v;
	int i;

	if (owner != NONE && owner != user_ep)
		return EBUSY;

	(void)need_buffers(FB_MAX_BUFFERS);

	memset(&m, 0, sizeof(m));
	m.width = width;
	m.height = height;
	m.stride = stride;
	m.format = FB_FORMAT_XRGB8888;
	m.size = (uint32_t)buf_size;
	m.nbuf = nbuf;
	m.shown = shown;
	for (i = 0; i < nbuf; i++) {
		v = vm_remap(user_ep, sef_self(), NULL, buf[i], buf_size);
		if (v == MAP_FAILED) {
			printf("fb: cannot map buffer %d into %d\n", i,
			    user_ep);
			return ENOMEM;
		}
		m.addr[i] = (uint64_t)(uintptr_t)v;
	}
	/* What the last owner left in them is not known. */
	for (i = 0; i < FB_MAX_BUFFERS; i++)
		span_add(i, 0, height);
	owner = user_ep;
	return sys_safecopyto(ep, gid, 0, (vir_bytes)&m, sizeof(m));
}

static int
do_flip(endpoint_t ep, cp_grant_id_t gid, endpoint_t user_ep)
{
	struct fb_flip f;
	int r;

	if (user_ep != owner)
		return EPERM;
	if ((r = sys_safecopyfrom(ep, gid, 0, (vir_bytes)&f, sizeof(f))) != OK)
		return r;
	if (f.buf >= (uint32_t)nbuf || (f.flags & ~FB_FLIP_GPU))
		return EINVAL;
	show((int)f.buf, f.y0, f.y1);
	return OK;
}

static uint64_t
now_us(void)
{
	u64_t ns;

	return minix_monotonic_ns(&ns) == 0 ? ns / 1000 : 0;
}

/*
 * FBIOC_ATTACH.  The screen has no frame start this driver knows of, so a
 * frame has reached it when it has been copied: before PRESENT returns.
 */
static int
do_attach(endpoint_t ep, cp_grant_id_t gid, endpoint_t user_ep)
{
	struct fb_attach a;
	void *v;

	if (owner != NONE && owner != user_ep)
		return EBUSY;
	if (need_buffers(FB_MAX_BUFFERS) <= ATTACH_BUF)
		return ENOMEM;

	/* What the last owner left there is not the new one's to see. */
	memset(buf[ATTACH_BUF], 0, buf_size);
	span_add(ATTACH_BUF, 0, height);

	v = vm_remap(user_ep, sef_self(), NULL, buf[ATTACH_BUF], buf_size);
	if (v == MAP_FAILED) {
		printf("fb: cannot map the frame into %d\n", user_ep);
		return ENOMEM;
	}

	memset(&a, 0, sizeof(a));
	a.addr = (uint64_t)(uintptr_t)v;
	a.width = width;
	a.height = height;
	a.stride = stride;
	a.format = FB_FORMAT_XRGB8888;
	owner = user_ep;
	attached = TRUE;
	memset(&last, 0, sizeof(last));
	told = 0;
	return sys_safecopyto(ep, gid, 0, (vir_bytes)&a, sizeof(a));
}

/* A part of a rectangle's side that is on the screen: [*lo, *hi). */
static int
clip(int32_t pos, uint32_t len, unsigned max, unsigned *lo, unsigned *hi)
{
	int64_t end = (int64_t)pos + len;

	*lo = pos < 0 ? 0 : (unsigned)pos;
	*hi = end < 0 ? 0 : end > max ? max : (unsigned)end;
	return *lo < *hi;
}

static int
do_present(endpoint_t ep, cp_grant_id_t gid, endpoint_t user_ep)
{
	static struct fb_present p;
	unsigned i, x0, x1, y0, y1;
	int r;

	if (user_ep != owner || !attached)
		return EPERM;
	if ((r = sys_safecopyfrom(ep, gid, 0, (vir_bytes)&p, sizeof(p))) != OK)
		return r;
	if (p.flags != 0)
		return EINVAL;

	/* The first one takes the screen over from the console, whole. */
	if (p.n == 0 || p.n > FB_MAX_RECTS || shown != ATTACH_BUF ||
	    stale[ATTACH_BUF].lo < stale[ATTACH_BUF].hi)
		show(ATTACH_BUF, 0, 0);
	else for (i = 0; i < p.n; i++)
		if (clip(p.rect[i].x, p.rect[i].w, width, &x0, &x1) &&
		    clip(p.rect[i].y, p.rect[i].h, height, &y0, &y1))
			copy_rect(ATTACH_BUF, x0, x1, y0, y1);

	last.seq = p.seq;
	last.time = now_us();
	if (selector != NONE) {
		chardriver_reply_select(selector, 0, CDEV_OP_RD);
		selector = NONE;
	}
	return OK;
}

static int
do_shown(endpoint_t ep, cp_grant_id_t gid, endpoint_t user_ep)
{
	if (user_ep != owner || !attached)
		return EPERM;
	last.now = now_us();
	told = last.seq;
	return sys_safecopyto(ep, gid, 0, (vir_bytes)&last, sizeof(last));
}

/* The frame is the owner's again as soon as PRESENT returns. */
int
arch_fb_select(int UNUSED(minor), unsigned int ops, endpoint_t endpt)
{
	int ready = 0;

	if (!attached)
		return EBADF;
	if (ops & CDEV_OP_WR)
		ready |= CDEV_OP_WR;
	if (ops & CDEV_OP_RD) {
		if (last.seq != told)
			ready |= CDEV_OP_RD;
		else if (ops & CDEV_NOTIFY)
			selector = endpt;
	}
	return ready;
}

static int
do_modes(endpoint_t ep, cp_grant_id_t gid)
{
	static struct fb_modes ms;

	memset(&ms, 0, sizeof(ms));
	ms.n = 1;
	ms.mode[0].width = width;
	ms.mode[0].height = height;
	ms.mode[0].hz = REFRESH;
	ms.mode[0].khz = (uint32_t)((uint64_t)width * height * REFRESH / 1000);
	return sys_safecopyto(ep, gid, 0, (vir_bytes)&ms, sizeof(ms));
}

static int
do_setmode(endpoint_t ep, cp_grant_id_t gid, endpoint_t user_ep)
{
	struct fb_setmode s;
	int r;

	if (owner != NONE && user_ep != owner)
		return EPERM;
	if ((r = sys_safecopyfrom(ep, gid, 0, (vir_bytes)&s, sizeof(s))) != OK)
		return r;
	if (s.width != width || s.height != height)
		return EINVAL;
	s.hz = REFRESH;
	s.stride = stride;
	return sys_safecopyto(ep, gid, 0, (vir_bytes)&s, sizeof(s));
}

/* FBIOC_LOG: the state, now. */
static int
do_log(endpoint_t ep, cp_grant_id_t gid)
{
	static struct fb_logdump d;
	char stats[256];

	fbcon_stats(stats, sizeof(stats));
	d.len = (uint32_t)snprintf(d.text, sizeof(d.text),
	    "firmware's screen %ux%u, %u bits, pitch %u, red at %u, at 0x%lx\n"
	    "buffer %d of %d shown, owner %d\n%s\n", width, height,
	    scr.mi_fb_bpp, scr.mi_fb_pitch, scr.mi_fb_red_pos,
	    (unsigned long)scr.mi_fb_addr, shown, nbuf, owner, stats);
	d.total = d.len;
	return sys_safecopyto(ep, gid, 0, (vir_bytes)&d, sizeof(d));
}

int
arch_fb_ioctl(int minor, unsigned long request, endpoint_t ep,
	cp_grant_id_t gid, endpoint_t user_ep)
{
	if (minor != 0 || status <= 0)
		return ENXIO;

	switch (request) {
	case FBIOC_MAP:		return do_map(ep, gid, user_ep);
	case FBIOC_FLIP:	return do_flip(ep, gid, user_ep);
	case FBIOC_MODES:	return do_modes(ep, gid);
	case FBIOC_SETMODE:	return do_setmode(ep, gid, user_ep);
	case FBIOC_LOG:		return do_log(ep, gid);
	case FBIOC_ATTACH:	return do_attach(ep, gid, user_ep);
	case FBIOC_PRESENT:	return do_present(ep, gid, user_ep);
	case FBIOC_SHOWN:	return do_shown(ep, gid, user_ep);
	case FBIOC_CURSOR_MAP:
	case FBIOC_CURSOR:	return ENODEV;	/* it goes into the frame */
	default:		return ENOTTY;
	}
}

/* This part asks for no interrupts, and leaves the screen as it is. */
void
arch_fb_intr(int UNUSED(minor), unsigned int UNUSED(mask))
{
}

void
arch_fb_exit(int UNUSED(minor))
{
}
