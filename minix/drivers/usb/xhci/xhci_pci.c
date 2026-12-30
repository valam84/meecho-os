/*
 * An xHCI on a PCI bus, which is where a PC has them: found by its class
 * rather than by a device tree, and with nothing in front of it to power up
 * or clock.  Built in place of xhci_find.c and the SoCs' glue.
 *
 * What there is to do instead is to take the controller away from the
 * firmware.  Until an operating system says it wants the thing, firmware
 * drives it from system management mode, to have a keyboard in its menus and
 * to pass a USB keyboard off as a PS/2 one.
 */

#include <minix/drivers.h>
#include <minix/ds.h>
#include <sys/mman.h>
#include <machine/pci.h>

#include "xhci.h"
#include "xhcireg.h"

#define USB_SUBCLASS		0x03	/* in PCI_BCR_SERIAL (0x0c) */
#define USB_IF_XHCI		0x30

/* Extended capability 1: who owns the controller. */
#define ECP_ID_LEGACY		1
#define   LEGACY_BIOS		0x00010000
#define   LEGACY_OS		0x01000000
#define ECP_LEGCTL		4	/* from the capability */
#define   LEGCTL_SMI_ENABLES	0x0000e011
#define   LEGCTL_SMI_EVENTS	0xe0000000	/* write one to clear */

/* Intel's chipsets of 2012-2014: which controller a connector is wired to. */
#define INTEL_XUSB2PR		0xd0	/* USB 2 lines go to the xHCI */
#define INTEL_XUSB2PRM		0xd4	/* ...and which of them can */
#define INTEL_USB3_PSSEN	0xd8	/* the same for SuperSpeed */
#define INTEL_USB3PRM		0xdc

static int devind;

static void
take_from_firmware(void)
{
	unsigned off, guard, ms;
	uint32_t v;

	off = XHCI_HCC1_XECP(xhci_rd(xhci.regs, XHCI_HCCPARAMS1));
	for (guard = 0; off != 0 && guard < 64; guard++) {
		if (off + 8 > xhci.info.size)
			return;
		v = xhci_rd(xhci.regs, off);
		if (XHCI_ECP_ID(v) == ECP_ID_LEGACY)
			break;
		if (XHCI_ECP_NEXT(v) == 0)
			return;
		off += XHCI_ECP_NEXT(v);
	}
	if (off == 0 || guard == 64)
		return;

	if (v & LEGACY_BIOS) {
		xhci_wr(xhci.regs, off, v | LEGACY_OS);
		for (ms = 0; ms < 1000; ms++) {
			v = xhci_rd(xhci.regs, off);
			if (!(v & LEGACY_BIOS))
				break;
			micro_delay(1000);
		}
		if (v & LEGACY_BIOS) {
			log_warn(&xhci_log, "the firmware did not let go of "
			    "the controller; taking it\n");
			xhci_wr(xhci.regs, off, (v & ~LEGACY_BIOS) | LEGACY_OS);
		} else
			log_info(&xhci_log, "the firmware let go of the "
			    "controller after %u ms\n", ms);
	}

	/* And it is not to be woken by what happens here from now on. */
	v = xhci_rd(xhci.regs, off + ECP_LEGCTL);
	xhci_wr(xhci.regs, off + ECP_LEGCTL,
	    (v & ~LEGCTL_SMI_ENABLES) | LEGCTL_SMI_EVENTS);
}

/*
 * On these chipsets a connector's USB 2 lines go to an EHCI until somebody
 * says otherwise, and this system has no driver for that.
 */
static void
route_ports(void)
{
	switch ((uint32_t)pci_attr_r16(devind, PCI_VID) << 16 |
	    pci_attr_r16(devind, PCI_DID)) {
	case 0x80861e31:	/* 7 series */
	case 0x80868c31:	/* 8 series */
	case 0x80869c31:	/* 8 series, low power */
	case 0x80868cb1:	/* 9 series */
	case 0x80869cb1:	/* 9 series, low power */
		pci_attr_w32(devind, INTEL_USB3_PSSEN,
		    pci_attr_r32(devind, INTEL_USB3PRM));
		pci_attr_w32(devind, INTEL_XUSB2PR,
		    pci_attr_r32(devind, INTEL_XUSB2PRM));
		log_info(&xhci_log, "USB 2 connectors routed here: 0x%x\n",
		    pci_attr_r32(devind, INTEL_XUSB2PR));
		break;
	}
}

static int
pci_up(void)
{
	void *regs;

	regs = vm_map_phys(SELF, (void *)xhci.info.base, xhci.info.size);
	if (regs == MAP_FAILED) {
		log_warn(&xhci_log, "cannot map the registers\n");
		return ENOMEM;
	}
	xhci.regs = (vir_bytes)regs;

	/* A device that is not there, or is asleep, reads as all ones. */
	if (xhci_rd(xhci.regs, XHCI_CAPLENGTH) == 0xffffffff) {
		log_warn(&xhci_log, "the controller does not answer\n");
		return ENXIO;
	}

	take_from_firmware();
	route_ports();
	return OK;
}

static const struct xhci_glue xhci_pci_glue = {
	.compatible	= "pci",
	.up		= pci_up,
};

int
xhci_find(struct xhci_devinfo *info, int skip)
{
	endpoint_t pci;
	uint16_t vid, did;
	uint64_t base;
	uint32_t size;
	int r, ioflag, irq;

	/* pci_init() panics without the server, and RS would try again. */
	if (ds_retrieve_label_endpt("pci", &pci) != OK) {
		log_warn(&xhci_log, "no PCI server is running\n");
		return ENXIO;
	}
	pci_init();

	/* The server shows only what the system configuration names. */
	for (r = pci_first_dev(&devind, &vid, &did); r > 0;
	    r = pci_next_dev(&devind, &vid, &did))
		if (pci_attr_r8(devind, PCI_BCR) == 0x0c &&
		    pci_attr_r8(devind, PCI_SCR) == USB_SUBCLASS &&
		    pci_attr_r8(devind, PCI_PIFR) == USB_IF_XHCI &&
		    skip-- == 0)
			break;
	if (r <= 0) {
		log_debug(&xhci_log, "no such controller\n");
		return ENXIO;
	}

	pci_reserve(devind);
	if ((r = pci_get_bar64(devind, PCI_BAR, &base, &size, &ioflag)) != OK ||
	    ioflag || base == 0) {
		log_warn(&xhci_log, "%04x:%04x has no registers to map (%d)\n",
		    vid, did, r);
		return ENXIO;
	}

	memset(info, 0, sizeof(*info));
	info->glue = &xhci_pci_glue;
	snprintf(info->node, sizeof(info->node), "%04x:%04x", vid, did);
	info->base = (phys_bytes)base;
	info->size = size;
	irq = pci_attr_r8(devind, PCI_ILR);
	info->irq = irq == 0 || irq == PCI_ILR_UNKNOWN ? -1 : irq;

	log_info(&xhci_log, "%s (%s) at 0x%lx, irq %d\n",
	    pci_slot_name(devind), info->node, (unsigned long)info->base,
	    info->irq);
	return OK;
}
