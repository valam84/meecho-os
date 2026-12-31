/*
 * The way to the card: which PCI device it is, its two windows, and the frame
 * the boot loader handed over.  Shared by the service that tries the card out
 * (radeon.c) and the one that drives the screen (../radeon_fb).
 */
#include <minix/drivers.h>
#include <minix/param.h>
#include <minix/sysutil.h>
#include <minix/vm.h>

#include <sys/mman.h>

#include <machine/pci.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "radeon.h"

static int devind = -1;
static u16_t command;			/* the PCI one, as it was found */
static uint32_t khz;

uint64_t
radeon_now(void)
{
	u64_t t;

	read_tsc_64(&t);
	return t / khz * 1000 + t % khz * 1000 / khz;
}

volatile void *
radeon_map_vram(struct radeon *rd, uint32_t off, size_t size)
{
	void *p;

	if (off + (uint64_t)size > rd->vram_bar_size)
		return NULL;
	p = vm_map_phys_wc(SELF, (void *)(rd->vram_bar + off), size);
	return p == MAP_FAILED ? NULL : p;
}

void
radeon_say(const char *fmt, ...)
{
	char line[160];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	printf("radeon: %s", line);
}

/* The PCI ids Linux lists for the family: 9900-991f and 9990-99a4. */
static int
is_aruba(u16_t vid, u16_t did)
{
#ifdef RADEON_BENCH_ID			/* port/test/radeon/qemu-radeon.py */
	if (vid == (RADEON_BENCH_ID >> 16) && did == (RADEON_BENCH_ID & 0xffff))
		return 1;
#endif
	return vid == 0x1002 && ((did >= 0x9900 && did <= 0x991f) ||
	    (did >= 0x9990 && did <= 0x99a4));
}

static int
find(void)
{
	u16_t vid, did;
	int d, r;

	pci_init();
	for (r = pci_first_dev(&d, &vid, &did); r == 1;
	    r = pci_next_dev(&d, &vid, &did)) {
		radeon_say("%s %04x:%04x board %04x:%04x command %x%s\n",
		    pci_slot_name(d), vid, did, pci_attr_r16(d, PCI_SUBVID),
		    pci_attr_r16(d, PCI_SUBDID), pci_attr_r16(d, PCI_CR),
		    devind < 0 && is_aruba(vid, did) ? ", this driver's" : "");
		if (devind < 0 && is_aruba(vid, did))
			devind = d;
	}
	return devind < 0 ? ENXIO : OK;
}

int
radeon_open(struct radeon *rd, int *irq)
{
	static struct kinfo kinfo;
	u64_t base;
	u32_t size;
	int io, r;

	if ((r = find()) != OK) {
		radeon_say("no graphics this driver knows\n");
		return r;
	}
	khz = tsc_get_khz();
	command = pci_attr_r16(devind, PCI_CR);
	pci_reserve(devind);
	/*
	 * The GPU needs to be no bus master to be looked at, nor to work on
	 * its own memory; only to send an MSI.
	 */
	pci_attr_w16(devind, PCI_CR, (pci_attr_r16(devind, PCI_CR) |
	    PCI_CR_MEM_EN) & ~PCI_CR_MAST_EN);

	if (pci_get_bar64(devind, PCI_BAR, &base, &size, &io) != OK || io) {
		radeon_say("no window onto video memory\n");
		return ENXIO;
	}
	rd->vram_bar = base;
	rd->vram_bar_size = size;
	if (pci_get_bar64(devind, PCI_BAR + 8, &base, &size, &io) != OK || io ||
	    size < 0x20000) {
		radeon_say("no registers\n");
		return ENXIO;
	}
#ifdef RADEON_BENCH_ID
	rd->vram_bar = base + 0x40000;
	rd->vram_bar_size = size - 0x40000;
#endif
	rd->regs = vm_map_phys(SELF, (void *)(vir_bytes)base, 0x20000);
	if (rd->regs == MAP_FAILED)
		return ENOMEM;
	radeon_say("video memory at %llx, %llu MB; registers at %llx; irq %u\n",
	    (unsigned long long)rd->vram_bar,
	    (unsigned long long)(rd->vram_bar_size >> 20),
	    (unsigned long long)base,
	    pci_attr_r8(devind, PCI_ILR));

	if ((r = sys_getkinfo(&kinfo)) == OK) {
		rd->scr_addr = kinfo.mbi.mi_fb_addr;
		rd->scr_width = kinfo.mbi.mi_fb_width;
		rd->scr_height = kinfo.mbi.mi_fb_height;
		rd->scr_pitch = kinfo.mbi.mi_fb_pitch;
		rd->scr_bpp = kinfo.mbi.mi_fb_bpp;
	}
#ifdef RADEON_BENCH_ID
	rd->scr_addr = rd->vram_bar;
	rd->scr_width = 1024;
	rd->scr_height = 768;
	rd->scr_pitch = 4096;
	rd->scr_bpp = 32;
#endif
	radeon_say("the boot loader's frame: %ux%u, %u bits, %u bytes a line, "
	    "at %llx\n", rd->scr_width, rd->scr_height, rd->scr_bpp,
	    rd->scr_pitch, (unsigned long long)rd->scr_addr);

	if (irq != NULL)
		*irq = pci_attr_r8(devind, PCI_ILR);
	return OK;
}

void
radeon_bus_master(int on)
{
	u16_t cr = pci_attr_r16(devind, PCI_CR);

	pci_attr_w16(devind, PCI_CR, on ? cr | PCI_CR_MAST_EN :
	    cr & ~PCI_CR_MAST_EN);
}

void
radeon_close(void)
{
	pci_attr_w16(devind, PCI_CR, command);
}
