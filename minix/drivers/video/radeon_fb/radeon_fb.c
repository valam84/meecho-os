/*
 * The screen of a machine with AMD's Trinity or Richland graphics: the arch
 * part of the frame buffer driver (../fb/fb.h) on the card itself (../radeon),
 * in place of the frame its firmware left.
 *
 * What that gains: frames of the panel's own size instead of a small one
 * stretched, and a frame that changes between two refreshes, never within
 * one.  Everybody draws into ordinary memory - the console into one buffer,
 * a display server into another (FBIOC_ATTACH) - and radeon_show.c brings it
 * to video memory.  The buffers of FBIOC_MAP, for a compositor that wants
 * the screen's own, are not given.
 *
 * The clocks, the timing and the link stay as the firmware set them.  What is
 * written is kept in DS first; the service puts it back when it is told to
 * go, and when it dies, its next instance does.
 *
 * The interrupt at a frame's start says when a frame is on the screen.
 * Should it stay away, the driver's tick looks, ten times a second: slow,
 * but nobody waits for ever.
 */
#include <minix/chardriver.h>
#include <minix/drivers.h>
#include <minix/ds.h>
#include <minix/fb.h>
#include <minix/minlib.h>
#include <minix/sysutil.h>
#include <minix/vm.h>

#include <sys/ioctl.h>
#include <sys/mman.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dev/videomode/videomode.h>
#include <dev/videomode/edidvar.h>

#include "fb.h"
#include "fbcon.h"
#include "fb_ioc.h"
#include "radeon.h"

#define HOME_KEY	"radeon_fb.home"

static int status;		/* 0 not yet, 1 up, -1 failed */
static struct radeon gpu;
static struct radeon_home home;
static struct radeon_show screen;

static uint32_t *console, *frame;	/* buffers in ordinary memory */
static size_t buf_size;
static int irq, hook, irq_on;

static endpoint_t owner = NONE;		/* has the screen by FBIOC_ATTACH */
static int attached;
static uint64_t told, shown_time;	/* the last frame told of; its time */
static endpoint_t selector = NONE;
static unsigned selected;		/* what it waits for */

static long use_dma = 1;		/* dma=0: the processor copies all */
static long use_native = 1;		/* native=0: the firmware's size */
static long whole_lb;			/* lb=1: more buffers for a large frame */

static struct { unsigned irqs, frames, ticked; } count;

static uint64_t
now_us(void)
{
	u64_t ns;

	return minix_monotonic_ns(&ns) == 0 ? ns / 1000 : 0;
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

/* Is there a new frame every sixtieth of a second still? */
static int
alive(void)
{
	uint32_t o = gpu.crtc[gpu.cur].off, was;
	uint64_t limit = radeon_now() + 200000;
	int n = 0;

	was = rd32(&gpu, CRTC_STATUS_FRAME_COUNT + o);
	while (n < 3 && radeon_now() < limit)
		if (rd32(&gpu, CRTC_STATUS_FRAME_COUNT + o) != was) {
			was = rd32(&gpu, CRTC_STATUS_FRAME_COUNT + o);
			n++;
		}
	return n == 3;
}

static int
bring_up(void)
{
	static struct radeon_home old;
	size_t len = sizeof(old);
	uint64_t off;
	const char *why;
	int r;

	(void)env_parse("dma", "d", 0, &use_dma, 0, 1);
	(void)env_parse("native", "d", 0, &use_native, 0, 1);
	(void)env_parse("lb", "d", 0, &whole_lb, 0, 1);
	if ((r = radeon_open(&gpu, &irq)) != OK)
		return r;

	/* One before this died with the screen: as it was, first. */
	if (ds_retrieve_mem(HOME_KEY, (char *)&old, &len) == OK &&
	    len == sizeof(old)) {
		radeon_say("the last instance left the screen changed; "
		    "putting it back\n");
		(void)radeon_restore(&gpu, &old);
		(void)ds_delete_mem(HOME_KEY);
	}

	if (radeon_look(&gpu) != 0) {
		radeon_say("the registers do not answer\n");
		return EIO;
	}
	if (use_native)
		radeon_want_native(&gpu);
	if ((why = radeon_room(&gpu)) != NULL) {
		radeon_say("the screen is left alone: %s\n", why);
		return ENXIO;
	}
	buf_size = (size_t)gpu.pitch * gpu.height;
	if ((console = alloc_buffer()) == NULL ||
	    (frame = alloc_buffer()) == NULL)
		return ENOMEM;

	radeon_show_init(&gpu, &screen, (uint8_t *)console);
	radeon_keep(&gpu, &home);
	if ((r = ds_publish_mem(HOME_KEY, &home, sizeof(home),
	    DSF_OVERWRITE)) != OK) {
		radeon_say("DS would not keep the registers: %d\n", r);
		return r;
	}

	/* Two writers on one screen would mix their text. */
	if ((r = sys_diagctl_screen(0)) != OK)
		radeon_say("the kernel would not give up the screen (%d)\n", r);

	off = gpu.room + RADEON_RING;
	if (gpu.width != gpu.scr_width || gpu.height != gpu.scr_height) {
		radeon_say_scaler(&gpu, "before");
		radeon_native(&gpu, off);
		if (whole_lb)
			radeon_native_buffers(&gpu);
	} else {
		wr32(&gpu, GRPH_FLIP_CONTROL + gpu.crtc[gpu.cur].off, 0);
		radeon_flip(&gpu, off);
	}
	if (radeon_flip_wait(&gpu, 200000) != 0 || !alive()) {
		(void)radeon_restore(&gpu, &home);
		(void)ds_delete_mem(HOME_KEY);
		(void)sys_diagctl_screen(1);
		radeon_say("the screen did not take the new frame; it is as it "
		    "was\n");
		return EIO;
	}
	radeon_say("the screen: %ux%u (it was %ux%u), %u.%03u frames a "
	    "second\n", gpu.width, gpu.height, gpu.scr_width, gpu.scr_height,
	    gpu.mhz / 1000, gpu.mhz % 1000);
	radeon_say_scaler(&gpu, "now");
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

static void
interrupts(int on)
{
	int r;

	if (on == irq_on)
		return;
	if (on) {
		/* No line, or none that is this card's: the clock will do. */
		if (irq <= 0 || irq == 255)
			return;
		hook = 0;
		if ((r = sys_irqsetpolicy(irq, 0, &hook)) != OK) {
			radeon_say("line %d refused: %d\n", irq, r);
			return;
		}
		if ((r = sys_irqenable(&hook)) != OK) {
			radeon_say("line %d not enabled: %d\n", irq, r);
			(void)sys_irqrmpolicy(&hook);
			return;
		}
		radeon_bus_master(TRUE);
		radeon_irq_start(&gpu, irq >= 32);
	} else {
		radeon_irq_stop(&gpu);
		radeon_bus_master(FALSE);
		(void)sys_irqdisable(&hook);
		(void)sys_irqrmpolicy(&hook);
	}
	irq_on = on;
}

/* What is ready for the screen's owner, and tell it if it waits for that. */
static unsigned
ready(void)
{
	return (screen.queued ? 0 : CDEV_OP_WR) |
	    (screen.seq != told ? CDEV_OP_RD : 0);
}

static void
wake(void)
{
	unsigned r = ready() & selected;

	if (selector == NONE || r == 0)
		return;
	chardriver_reply_select(selector, 0, r);
	selected &= ~r;
	if (selected == 0)
		selector = NONE;
}

static int
progress(void)
{
	int r = radeon_progress(&gpu, &screen);

	if (r & RADEON_SHOWN) {
		shown_time = now_us();
		count.frames++;
	}
	if (attached && r != 0)
		wake();
	return r;
}

void
arch_fb_intr(int UNUSED(minor), unsigned int UNUSED(mask))
{
	uint64_t limit;

	if (!irq_on)
		return;
	count.irqs++;
	(void)radeon_irq_take(&gpu);
	/* The address may be taken a moment after the interrupt was sent. */
	limit = radeon_now() + 200;
	while (progress() == 0 && screen.flipping && radeon_now() < limit)
		;
	(void)sys_irqenable(&hook);
}

void
arch_fb_tick(int minor)
{
	if (minor == 0 && status > 0 && progress() != 0)
		count.ticked++;
}

/* SIGTERM: the screen as the firmware had it, for whoever comes next. */
void
arch_fb_exit(int minor)
{
	if (minor != 0 || status <= 0)
		return;
	interrupts(FALSE);
	radeon_show_rest(&gpu, &screen);
	(void)radeon_restore(&gpu, &home);
	(void)ds_delete_mem(HOME_KEY);
	radeon_close();
	(void)sys_diagctl_screen(1);
	status = -1;
}

static uint32_t *
drawn(void)
{
	return attached ? frame : console;
}

int
arch_get_device(int minor, struct device *dev)
{
	if (minor != 0 || status <= 0)
		return ENXIO;
	dev->dv_base = (vir_bytes)drawn();
	dev->dv_size = buf_size;
	return OK;
}

int
arch_get_varscreeninfo(int minor, struct fb_var_screeninfo *v)
{
	if (minor != 0 || status <= 0)
		return ENXIO;
	memset(v, 0, sizeof(*v));
	v->xres = gpu.width;
	v->yres = v->yres_virtual = gpu.height;
	v->xres_virtual = gpu.pitch / 4;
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
	return v->xres == gpu.width && v->yres == gpu.height &&
	    v->bits_per_pixel == 32 && v->yoffset == 0 ? OK : EINVAL;
}

int
arch_get_fixscreeninfo(int minor, struct fb_fix_screeninfo *f)
{
	if (minor != 0 || status <= 0)
		return ENXIO;
	memset(f, 0, sizeof(*f));
	strlcpy(f->id, "radeon", sizeof(f->id));
	f->line_length = gpu.pitch;
	return OK;
}

int
arch_pan_display(int minor, struct fb_var_screeninfo *v)
{
	if (minor != 0 || status <= 0)
		return ENXIO;
	return v->xoffset == 0 && v->yoffset == 0 ? OK : EINVAL;
}

/* The console, or write(2). */
void
arch_fb_flush(int minor, size_t off, size_t len)
{
	struct radeon_area a;
	size_t y0, y1;

	if (minor != 0 || status <= 0 || len == 0 || off >= buf_size)
		return;
	len = MIN(len, buf_size - off);
	y0 = off / gpu.pitch;
	y1 = (off + len + gpu.pitch - 1) / gpu.pitch;
	a.n = 0;
	radeon_area_add(&gpu, &a, 0, (int64_t)y0, gpu.width, y1 - y0);
	(void)progress();
	radeon_direct(&gpu, &screen, &a);
}

/* The screen's owner is gone: the console's buffer comes back. */
void
arch_fb_release(int minor)
{
	struct radeon_area all;

	if (minor != 0 || status <= 0 || !attached)
		return;
	interrupts(FALSE);
	attached = FALSE;
	owner = selector = NONE;
	selected = 0;

	/* The frame that waits, if one does, is the console's by now. */
	screen.src = (uint8_t *)console;
	radeon_show_rest(&gpu, &screen);
	while (screen.flipping && radeon_flip_wait(&gpu, 100000) == 0)
		(void)radeon_progress(&gpu, &screen);
	radeon_area_all(&all);
	radeon_direct(&gpu, &screen, &all);
	radeon_say("%u frames shown, %u interrupts, %u found by the clock; "
	    "%llu pixels each, longest copy %u us, %u by DMA\n",
	    count.frames, count.irqs, count.ticked, (unsigned long long)(screen.pixels /
	    (screen.flips ? screen.flips : 1)), screen.worst,
	    screen.dmas);
}

void
arch_fb_read_overlay(int UNUSED(minor), u64_t UNUSED(pos),
	size_t UNUSED(size), endpoint_t UNUSED(ep), cp_grant_id_t UNUSED(gid))
{
	/* Nothing lies over the frame. */
}

static int
do_attach(endpoint_t ep, cp_grant_id_t gid, endpoint_t user_ep)
{
	struct radeon_area all;
	struct fb_attach a;
	void *v;

	if (owner != NONE && owner != user_ep)
		return EBUSY;

	/* What the last owner left there is not the new one's to see. */
	if (!attached)
		memset(frame, 0, buf_size);
	v = vm_remap(user_ep, sef_self(), NULL, frame, buf_size);
	if (v == MAP_FAILED) {
		radeon_say("cannot map the frame into %d\n", user_ep);
		return ENOMEM;
	}

	memset(&a, 0, sizeof(a));
	a.addr = (uint64_t)(uintptr_t)v;
	a.width = gpu.width;
	a.height = gpu.height;
	a.stride = gpu.pitch;
	a.format = FB_FORMAT_XRGB8888;
	a.refresh = gpu.mhz;
	a.caps = FB_CAP_VSYNC;
	owner = user_ep;
	if (!attached) {
		attached = TRUE;
		screen.src = (uint8_t *)frame;
		screen.seq = screen.flip_seq = told = 0;
		screen.flips = screen.worst = 0;
		screen.pixels = 0;
		memset(&count, 0, sizeof(count));
		shown_time = 0;
		/* The first frame takes the screen from the console, whole. */
		radeon_area_all(&all);
		screen.need[0] = screen.need[1] = all;
		screen.dmas = 0;
		screen.dma = use_dma && radeon_dma_start(&gpu) == 0;
		interrupts(TRUE);
	}
	return sys_safecopyto(ep, gid, 0, (vir_bytes)&a, sizeof(a));
}

static int
do_present(endpoint_t ep, cp_grant_id_t gid, endpoint_t user_ep)
{
	static struct fb_present p;
	struct radeon_area a;
	unsigned i;
	int r;

	if (user_ep != owner || !attached)
		return EPERM;
	if ((r = sys_safecopyfrom(ep, gid, 0, (vir_bytes)&p, sizeof(p))) != OK)
		return r;
	if (p.flags != 0)
		return EINVAL;

	a.n = 0;
	if (p.n == 0 || p.n > FB_MAX_RECTS)
		radeon_area_all(&a);
	else for (i = 0; i < p.n; i++)
		radeon_area_add(&gpu, &a, p.rect[i].x, p.rect[i].y,
		    p.rect[i].w, p.rect[i].h);
	(void)progress();
	return radeon_present(&gpu, &screen, &a, p.seq) == 0 ? OK : EAGAIN;
}

static int
do_shown(endpoint_t ep, cp_grant_id_t gid, endpoint_t user_ep)
{
	struct fb_shown s;

	if (user_ep != owner || !attached)
		return EPERM;
	memset(&s, 0, sizeof(s));
	s.seq = told = screen.seq;
	s.time = shown_time;
	s.now = now_us();
	s.period = (uint32_t)(1000000000ull / gpu.mhz);
	return sys_safecopyto(ep, gid, 0, (vir_bytes)&s, sizeof(s));
}

int
arch_fb_select(int UNUSED(minor), unsigned int ops, endpoint_t endpt)
{
	unsigned r;

	if (!attached)
		return EBADF;
	(void)progress();
	r = ready() & ops;
	ops &= CDEV_OP_RD | CDEV_OP_WR | CDEV_NOTIFY;
	if ((ops & CDEV_NOTIFY) && (ops & ~(r | CDEV_NOTIFY)) != 0) {
		if (selector != endpt)
			selected = 0;
		selector = endpt;
		selected |= ops & ~(r | CDEV_NOTIFY);
	}
	return (int)r;
}

/* The one mode there is. */
static int
do_modes(endpoint_t ep, cp_grant_id_t gid)
{
	static struct fb_modes ms;
	const struct radeon_crtc *c = &gpu.crtc[gpu.cur];

	memset(&ms, 0, sizeof(ms));
	ms.n = 1;
	ms.mode[0].width = gpu.width;
	ms.mode[0].height = gpu.height;
	ms.mode[0].hz = (gpu.mhz + 500) / 1000;
	ms.mode[0].khz = (uint32_t)((uint64_t)c->htotal * c->vtotal *
	    gpu.mhz / 1000000);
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
	if (s.width != gpu.width || s.height != gpu.height)
		return EINVAL;
	s.hz = (gpu.mhz + 500) / 1000;
	s.stride = gpu.pitch;
	return sys_safecopyto(ep, gid, 0, (vir_bytes)&s, sizeof(s));
}

static int
do_log(endpoint_t ep, cp_grant_id_t gid)
{
	static struct fb_logdump d;
	char stats[256];

	fbcon_stats(stats, sizeof(stats));
	d.len = (uint32_t)snprintf(d.text, sizeof(d.text),
	    "radeon %ux%u, %u.%03u Hz, frame %d on the screen%s%s, owner %d\n"
	    "%u frames, %u interrupts, %u by the clock, longest copy %u us\n"
	    "%s\n", gpu.width, gpu.height, gpu.mhz / 1000, gpu.mhz % 1000,
	    screen.front, screen.flipping ? ", next on its way" : "",
	    screen.queued ? ", one waits" : "", owner, count.frames,
	    count.irqs, count.ticked, screen.worst, stats);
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
	case FBIOC_ATTACH:	return do_attach(ep, gid, user_ep);
	case FBIOC_PRESENT:	return do_present(ep, gid, user_ep);
	case FBIOC_SHOWN:	return do_shown(ep, gid, user_ep);
	case FBIOC_MODES:	return do_modes(ep, gid);
	case FBIOC_SETMODE:	return do_setmode(ep, gid, user_ep);
	case FBIOC_LOG:		return do_log(ep, gid);
	default:		return ENOTTY;
	}
}
