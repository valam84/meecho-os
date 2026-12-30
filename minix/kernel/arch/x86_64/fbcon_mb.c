/*
 * The frame buffer of the kernel's console (kernel/fbcon.c) on a PC: the one
 * the firmware made (GOP on UEFI, VBE on BIOS) and GRUB passed on in its
 * Multiboot 2 information.  QEMU's -kernel passes none.
 *
 * It is mapped twice.  From the first message on it is drawn on through
 * head.S's map of the low 4 GiB; when the kernel makes its own page tables,
 * which map RAM and nothing else, it moves to a window of its own, mapped
 * write-combining.  A frame buffer above 4 GiB - firmware may put the graphics
 * card's memory anywhere - waits for that window, and what was said until
 * then is said again from the message buffer.
 */

#include "kernel/kernel.h"

#include <machine/vm.h>

#include "kernel/fbcon.h"
#include "arch_proto.h"

/*
 * The last 4 GiB of the kernel's 512; the linear map of RAM ends far below.
 */
#define FB_WINDOW	(KERNEL_VA_OFFSET + (508UL << 30))
#define FB_MAX_SIZE	(1UL << 30)
#define FB_PAGE_MASK	((1UL << 21) - 1)	/* keep large pages possible */

#define EARLY_MAP_END	(4UL << 30)		/* head.S */

static struct fbcon_desc desc;
static phys_bytes fb_base, fb_size;		/* whole pages */
static int started;

static enum fb_format
format_of(const struct multiboot_info *mbi)
{
	if (mbi->mi_fb_bpp == 16)
		return mbi->mi_fb_green_size == 6 && mbi->mi_fb_red_pos == 11 ?
		    FB_RGB565 : FB_NONE;
	if (mbi->mi_fb_red_size != 8 || mbi->mi_fb_green_size != 8 ||
	    mbi->mi_fb_blue_size != 8 || mbi->mi_fb_green_pos != 8)
		return FB_NONE;
	if (mbi->mi_fb_red_pos == 16 && mbi->mi_fb_blue_pos == 0)
		return mbi->mi_fb_bpp == 32 ? FB_XRGB8888 :
		    mbi->mi_fb_bpp == 24 ? FB_RGB888 : FB_NONE;
	if (mbi->mi_fb_red_pos == 0 && mbi->mi_fb_blue_pos == 16 &&
	    mbi->mi_fb_bpp == 32)
		return FB_XBGR8888;
	return FB_NONE;
}

void
fbcon_init(const kinfo_t *cbi)
{
	const struct multiboot_info *mbi = &cbi->mbi;
	phys_bytes size = (phys_bytes)mbi->mi_fb_pitch * mbi->mi_fb_height;
	unsigned least;

	desc.width = mbi->mi_fb_width;
	desc.height = mbi->mi_fb_height;
	desc.stride = mbi->mi_fb_pitch;
	desc.format = format_of(mbi);
	if (mbi->mi_fb_addr == 0 || desc.format == FB_NONE || size == 0 ||
	    size > FB_MAX_SIZE || desc.stride < (u64_t)desc.width *
	    fbcon_bytes(desc.format) || mbi->mi_fb_addr + size < size)
		return;

	/* Doubled where the plain font is small; the fb driver does the same. */
	least = desc.width < desc.height ? desc.width : desc.height;
	desc.scale = least >= 1000 ? 2 : 1;

	fb_base = pg_rounddown(mbi->mi_fb_addr);
	fb_size = pg_roundup(mbi->mi_fb_addr + size) - fb_base;
	fbcon_offset = mbi->mi_fb_addr - fb_base;

	if (fb_base + fb_size <= EARLY_MAP_END) {
		fbcon_base = phys2vir(fb_base);
		fbcon_start(&desc);
		started = 1;
	}
}

/* What pg_mapkernel() is to map, and where; zero when there is nothing. */
phys_bytes
fbcon_window(phys_bytes *pa, vir_bytes *va)
{
	*pa = fb_base;
	*va = FB_WINDOW + (fb_base & FB_PAGE_MASK);
	return fb_size;
}

/* The kernel runs on its own page tables now. */
void
fbcon_move(void)
{
	int i, n;

	if (fb_size == 0)
		return;
	fbcon_base = FB_WINDOW + (fb_base & FB_PAGE_MASK);
	if (started)
		return;

	fbcon_start(&desc);
	started = 1;
	for (n = kmessages.km_size; n > 0; n--) {
		i = (kmessages.km_next + _KMESS_BUF_SIZE - n) %
		    _KMESS_BUF_SIZE;
		fbcon_putc(kmessages.km_buf[i]);
	}
}
