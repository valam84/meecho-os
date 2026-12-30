/*
 * The Radeon of AMD's Trinity and Richland APUs (family ARUBA; the first
 * machine is an HP Pavilion 15 with a Radeon HD 8610G).
 *
 * So far this is a service that is started, answers and leaves:
 *
 *	minix-service -f up /service/radeon -args "flip=6 dma=1 irq=1"
 *
 * Without arguments it only reads: what the firmware left running.  With
 *
 *   flip=S	S seconds of drawing on the shown frame, then S seconds of
 *		showing one frame after another as the screen starts anew
 *   dma=1	fill and copy video memory with the GPU's DMA engine
 *   irq=1	a second of interrupts at the start of every frame
 *
 * it writes as few registers as that takes and puts them back.  It never
 * touches the mode, clocks, voltages, or the video BIOS, and uses only video
 * memory that no screen shows.  The fb service goes on drawing the console on
 * the firmware's frame all the while, and that frame is shown again at the
 * end - so nothing depends on this service, and any answer but "right" leaves
 * the machine as it was before.
 *
 * NOT YET RUN ON THE HARDWARE.  Written from the Linux sources and tried
 * against a model made from the same sources (port/test/radeon), so nothing
 * starts it: a person does, with gputest(sh).
 *
 * -f: a service that leaves is otherwise started again.
 */
#include <minix/drivers.h>
#include <minix/param.h>
#include <minix/sysutil.h>
#include <minix/vm.h>

#include <sys/mman.h>

#include <machine/pci.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "radeon.h"

static struct radeon gpu;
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

static int
radeon_init(int UNUSED(type), sef_init_info_t *UNUSED(info))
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
	gpu.vram_bar = base;
	gpu.vram_bar_size = size;
	if (pci_get_bar64(devind, PCI_BAR + 8, &base, &size, &io) != OK || io ||
	    size < 0x20000) {
		radeon_say("no registers\n");
		return ENXIO;
	}
#ifdef RADEON_BENCH_ID
	gpu.vram_bar = base + 0x40000;
	gpu.vram_bar_size = size - 0x40000;
#endif
	gpu.regs = vm_map_phys(SELF, (void *)(vir_bytes)base, 0x20000);
	if (gpu.regs == MAP_FAILED)
		return ENOMEM;
	radeon_say("video memory at %llx, %llu MB; registers at %llx; irq %u\n",
	    (unsigned long long)gpu.vram_bar,
	    (unsigned long long)(gpu.vram_bar_size >> 20),
	    (unsigned long long)base,
	    pci_attr_r8(devind, PCI_ILR));

	if ((r = sys_getkinfo(&kinfo)) == OK) {
		gpu.scr_addr = kinfo.mbi.mi_fb_addr;
		gpu.scr_width = kinfo.mbi.mi_fb_width;
		gpu.scr_height = kinfo.mbi.mi_fb_height;
		gpu.scr_pitch = kinfo.mbi.mi_fb_pitch;
		gpu.scr_bpp = kinfo.mbi.mi_fb_bpp;
	}
#ifdef RADEON_BENCH_ID
	gpu.scr_addr = gpu.vram_bar;
	gpu.scr_width = 1024;
	gpu.scr_height = 768;
	gpu.scr_pitch = 4096;
	gpu.scr_bpp = 32;
#endif
	radeon_say("the boot loader's frame: %ux%u, %u bits, %u bytes a line, "
	    "at %llx\n", gpu.scr_width, gpu.scr_height, gpu.scr_bpp,
	    gpu.scr_pitch, (unsigned long long)gpu.scr_addr);

	if (radeon_look(&gpu) != 0) {
		radeon_say("the registers do not answer\n");
		return EIO;
	}
	return OK;
}

/* A second of frames, counted by the interrupts they make. */
static void
irq_test(void)
{
	message m;
	const char *why;
	int hook, irq, r, status;
	unsigned n = 0, frames = 0;
	u16_t cr;

	if ((why = radeon_room(&gpu)) != NULL) {
		radeon_say("IRQ: not tried: %s\n", why);
		return;
	}
	if (rd32(&gpu, IH_RB_CNTL) & IH_RB_ENABLE) {
		radeon_say("IRQ: not tried: the firmware is using them\n");
		return;
	}
	irq = pci_attr_r8(devind, PCI_ILR);
	hook = 0;
	if ((r = sys_irqsetpolicy(irq, 0, &hook)) != OK ||
	    (r = sys_irqenable(&hook)) != OK) {
		radeon_say("IRQ: not tried: line %d refused, %d\n", irq, r);
		return;
	}
	cr = pci_attr_r16(devind, PCI_CR);
	pci_attr_w16(devind, PCI_CR, cr | PCI_CR_MAST_EN);
	radeon_irq_start(&gpu, irq >= 32);
	sys_setalarm(sys_hz(), 0);
	for (;;) {
		if (sef_receive_status(ANY, &m, &status) != OK)
			break;
		if (!is_ipc_notify(status))
			continue;
		if (_ENDPOINT_P(m.m_source) == CLOCK)
			break;
		if (_ENDPOINT_P(m.m_source) != HARDWARE)
			continue;
		n++;
		frames += radeon_irq_take(&gpu);
		/* A line that never falls would starve everybody. */
		if (n > 10000)
			break;
		sys_irqenable(&hook);
	}
	r = rd32(&gpu, IH_RB_WPTR);
	radeon_irq_stop(&gpu);
	sys_irqdisable(&hook);
	sys_irqrmpolicy(&hook);
	pci_attr_w16(devind, PCI_CR, cr);

	/* One a frame, give or take the ends of the second. */
	why = frames + 2 >= gpu.mhz / 1000 && frames <= gpu.mhz / 1000 + 2 &&
	    n + 2 >= frames && n <= frames + 2 ? "right" : "FAILED";
	radeon_say("IRQ: %s; line %d, %u interrupts and %u frames in a second, "
	    "wptr %x\n", why, irq, n, frames, r);
}

/* Let the console catch up: a test that stops the machine must not take the
 * lines before it along. */
static void
breathe(void)
{
	tickdelay(sys_hz() / 2);
}

int
main(int argc, char *argv[])
{
	long flip = 0, dma = 0, irq = 0;

	env_setargs(argc, argv);
	(void)env_parse("flip", "d", 0, &flip, 0, 60);
	(void)env_parse("dma", "d", 0, &dma, 0, 1);
	(void)env_parse("irq", "d", 0, &irq, 0, 1);

	sef_setcb_init_fresh(radeon_init);
	sef_startup();

	radeon_report(&gpu);
	breathe();
	if (flip > 0) {
		radeon_flip_test(&gpu, (unsigned)flip);
		breathe();
	}
	if (dma) {
		radeon_dma_test(&gpu);
		breathe();
	}
	if (irq)
		irq_test();

	pci_attr_w16(devind, PCI_CR, command);
	radeon_say("done\n");
	return 0;
}
