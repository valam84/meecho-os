#ifndef _OHCI_H
#define _OHCI_H

/*
 * OHCI: the controllers behind the USB 2 connectors of AMD's PCs up to about
 * 2016.  Each of those connectors belongs to a pair - an EHCI for high speed
 * and an OHCI for everything slower - and a mouse or a keyboard is slower.
 *
 * One service drives all of them, and it does so in the shape of an xHCI:
 *
 *   ohci.c		this service's life, and the PCI side: finding the
 *			controllers, taking them from the firmware, sending
 *			the EHCIs' ports here
 *   ohci_hc.c		what xhci_ring.c is to an xHCI: commands, doorbells,
 *			ports and events - done here in software, on top of
 *			an OHCI's endpoint and transfer descriptors
 *   ../xhci/xhci_{mem,dev,tree,urb}.c
 *			enumeration, hubs, the clients' protocol: xhci's own
 *			files, unchanged, which do not know the difference
 *
 * So "struct xhci" here is one controller with the root ports of all the
 * OHCIs in a row, "slots" are addresses this driver gives out itself, and
 * a "ring" is memory only the processor reads.
 */

#include "xhci.h"
#include "xhcireg.h"

#define OHCI_MAX_HCS		8
#define OHCI_MAX_SLOTS		64	/* and so the highest USB address */

/* Registers. */
#define OHCI_REVISION		0x00
#define OHCI_CONTROL		0x04
#define   CTL_CBSR		0x003	/* four control EDs to a bulk one */
#define   CTL_PLE		0x004	/* lists: periodic, */
#define   CTL_CLE		0x010	/* control */
#define   CTL_BLE		0x020	/* and bulk */
#define   CTL_HCFS		0x0c0	/* 0: reset */
#define   CTL_OPERATIONAL	0x080
#define   CTL_IR		0x100	/* the firmware has it */
#define   CTL_RWC		0x200
#define OHCI_CMDSTATUS		0x08
#define   CMD_HCR		0x1	/* reset */
#define   CMD_CLF		0x2	/* there is work on the control list */
#define   CMD_BLF		0x4	/* ...on the bulk list */
#define   CMD_OCR		0x8	/* let go of it, firmware */
#define OHCI_INTSTATUS		0x0c
#define OHCI_INTENABLE		0x10
#define OHCI_INTDISABLE		0x14
#define   INT_WDH		0x00000002	/* the done list was written */
#define   INT_SF		0x00000004	/* a frame began */
#define   INT_UE		0x00000010	/* the controller gave up */
#define   INT_RHSC		0x00000040	/* a root port changed */
#define   INT_OC		0x40000000
#define   INT_MIE		0x80000000
#define OHCI_HCCA		0x18
#define OHCI_CONTROL_HEAD	0x20
#define OHCI_CONTROL_CUR	0x24
#define OHCI_BULK_HEAD		0x28
#define OHCI_BULK_CUR		0x2c
#define OHCI_FMINTERVAL		0x34
#define OHCI_FMNUMBER		0x3c
#define OHCI_PERIODICSTART	0x40
#define OHCI_LSTHRESH		0x44
#define OHCI_RHDESCA		0x48
#define OHCI_RHSTATUS		0x50
#define   RHS_LPSC		0x00010000	/* write: power to all ports */
#define OHCI_RHPORT(n)		(0x54 + (n) * 4)
#define   PORT_CCS		0x00000001	/* connected */
#define   PORT_PES		0x00000002	/* enabled */
#define   PORT_PRS		0x00000010	/* write: reset; read: resetting */
#define   PORT_PPS		0x00000100	/* write: power on */
#define   PORT_LSDA		0x00000200	/* low speed */
#define   PORT_CSC		0x00010000	/* what changed, one to clear */
#define   PORT_PESC		0x00020000
#define   PORT_PSSC		0x00040000
#define   PORT_OCIC		0x00080000
#define   PORT_PRSC		0x00100000

/* One controller, as ohci.c found it. */
struct ohci_hc {
	char name[24];		/* where on the bus */
	vir_bytes regs;
	int irq;		/* -1: none */
	int irq_hook;
	int polled;		/* its line is silent */

	unsigned first_port;	/* its root ports among xhci.nports */
	unsigned nports;

	vir_bytes page;		/* the HCCA and the lists' fixed heads */
	phys_bytes page_phys;
	unsigned load[32];	/* interrupt endpoints on each phase */
};

extern struct ohci_hc ohci_hc[OHCI_MAX_HCS];
extern unsigned ohci_nhcs;

int ohci_hc_init(void);			/* the shared memory */
int ohci_hc_start(struct ohci_hc *hc);
void ohci_hc_stop(struct ohci_hc *hc);
void ohci_hc_poll(struct ohci_hc *hc);

#endif /* _OHCI_H */
