/*
 * The frame buffer of the kernel's console (kernel/fbcon.c) on AArch64: a
 * "simple-framebuffer" node of the device tree - in /chosen, usually - which
 * names the memory being scanned out, its geometry and its pixel format.  The
 * Mi Pad 4 has one.  QEMU's virt and the CB2, whose U-Boot has no video, do
 * not, and get no console on the screen from the kernel.
 */

#include <string.h>
#include <sys/types.h>
#include <minix/type.h>
#include "kernel/kernel.h"
#include "kernel/vm.h"
#include "kernel/fbcon.h"
#include "arch_proto.h"
#include <minix/fdt.h>

static kern_phys_map fb_phys_map;

struct fb_scan {
	u64_t addr, size;
	unsigned width, height, stride;
	enum fb_format format;
	int found;
};

/*===========================================================================*
 *				prop_u32				     *
 *===========================================================================*/
static int
prop_u32(const struct fdt_node *node, const char *name, unsigned *v)
{
	const void *p;
	unsigned len;

	if ((p = fdt_getprop(node, name, &len)) == NULL || len != 4)
		return 0;
	*v = (unsigned)fdt_read_cells(p, 1);
	return 1;
}

/*===========================================================================*
 *				scan_fb					     *
 *===========================================================================*/
static int
scan_fb(void *cookie, int depth, const char *name, const struct fdt_node *node)
{
	struct fb_scan *s = cookie;
	const char *p;
	unsigned len;

	(void)depth;
	(void)name;

	if (!fdt_node_is_compatible(node, "simple-framebuffer"))
		return 0;

	/* A loader that did not light the display leaves the node disabled. */
	if ((p = fdt_getprop(node, "status", &len)) != NULL && len > 0 &&
	    strcmp(p, "okay") != 0 && strcmp(p, "ok") != 0)
		return 0;

	if (fdt_node_reg(node, 0, &s->addr, &s->size) != 0 ||
	    !prop_u32(node, "width", &s->width) ||
	    !prop_u32(node, "height", &s->height) ||
	    !prop_u32(node, "stride", &s->stride))
		return 0;

	if ((p = fdt_getprop(node, "format", &len)) == NULL || len == 0)
		return 0;
	if (!strcmp(p, "a8r8g8b8") || !strcmp(p, "x8r8g8b8"))
		s->format = FB_XRGB8888;
	else if (!strcmp(p, "a8b8g8r8") || !strcmp(p, "x8b8g8r8"))
		s->format = FB_XBGR8888;
	else if (!strcmp(p, "r5g6b5"))
		s->format = FB_RGB565;
	else
		return 0;	/* a format nobody here can draw in */

	s->found = 1;
	return 1;
}

/*===========================================================================*
 *				fbcon_init				     *
 *===========================================================================*/
void
fbcon_init(phys_bytes dtb)
{
	struct fbcon_desc d;
	struct fb_scan s;
	phys_bytes base, end;

	memset(&s, 0, sizeof(s));
	if (dtb == 0 || !fdt_valid((const void *)dtb))
		return;
	(void)fdt_walk((const void *)dtb, scan_fb, &s);
	if (!s.found || s.width == 0 || s.height == 0)
		return;

	if ((u64_t)s.stride * s.height > s.size ||
	    s.stride < s.width * fbcon_bytes(s.format))
		return;		/* the node contradicts itself; draw nothing */

	d.format = s.format;
	d.width = s.width;
	d.height = s.height;
	d.stride = s.stride;

	/*
	 * Doubled on anything a thousand pixels across or more: Spleen 8x16
	 * on the Mi Pad 4's 1200x1920 eight-inch panel is under a millimetre
	 * wide, and 75 columns that can be read beat 150 that cannot.
	 */
	d.scale = (d.width < d.height ? d.width : d.height) >= 1000 ? 2 : 1;

	base = (phys_bytes)s.addr & ~(phys_bytes)(AARCH64_PAGE_SIZE - 1);
	end = ((phys_bytes)(s.addr + (u64_t)s.stride * s.height) +
	    AARCH64_PAGE_SIZE - 1) & ~(phys_bytes)(AARCH64_PAGE_SIZE - 1);
	fbcon_offset = (vir_bytes)(s.addr - base);
	fbcon_base = (vir_bytes)base;

	/*
	 * The same arrangement as the UART's (serial.c): physical until the
	 * MMU comes on - when that is the address to use - and rewritten by
	 * pre_init_high() to the device mapping after. The range is a no-map
	 * reservation on every machine that has one of these nodes, so the
	 * linear map of RAM has a hole there and the two do not collide
	 * (pre_init.c, scan_reserved()).
	 */
	kern_phys_map_ptr(base, end - base, VMMF_UNCACHED | VMMF_WRITE,
	    &fb_phys_map, (vir_bytes)&fbcon_base);

	fbcon_start(&d);
}
