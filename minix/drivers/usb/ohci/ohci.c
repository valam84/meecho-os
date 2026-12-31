/*
 * The OHCI service: finding the controllers, their interrupts, and the main
 * loop.  What it is made of, and why it looks like xhci, is in ohci.h.
 *
 * Arguments: log=N, irq=0 (look at the controllers by the clock instead).
 */

#include <minix/drivers.h>
#include <minix/ds.h>
#include <minix/sysutil.h>
#include <sys/mman.h>
#include <machine/pci.h>

#include "ohci.h"

struct xhci xhci;		/* all the controllers, as if one */

struct log xhci_log = {
	.name = "ohci",
	.log_level = LEVEL_INFO,
	.log_func = default_log
};

static int use_irq = 1;
static int polling;		/* some controller's line is silent */

/* Requests that came while a transfer was under way; see xhci.c. */
#define MAX_DEFER	8
static message deferred[MAX_DEFER];
static unsigned ndeferred;

void
xhci_defer(message *m, int ipc_status)
{
	(void)ipc_status;
	if (ndeferred == MAX_DEFER) {
		log_warn(&xhci_log, "no room to put aside a request from %d; "
		    "it is dropped\n", m->m_source);
		return;
	}
	deferred[ndeferred++] = *m;
}

static void
run_deferred(void)
{
	message m;

	/* Root ports first, and only between transfers. */
	if (xhci.port_news != 0 && !xhci_urb_busy())
		xhci_root_ports();

	while (ndeferred > 0 && !xhci_urb_busy()) {
		m = deferred[0];
		ndeferred--;
		memmove(deferred, deferred + 1, ndeferred * sizeof(m));
		xhci_urb_message(&m);
	}
}

/*
 * The clock has two uses: the deadline of a client's transfer, and looking at
 * controllers that do not interrupt.  One alarm does for both.
 */
static clock_t deadline;		/* 0: none */

static void
set_clock(void)
{
	clock_t now = getticks();

	if (polling)
		sys_setalarm(1, 0);
	else if (deadline != 0)
		sys_setalarm(deadline > now ? deadline - now : 1, 0);
	else
		sys_setalarm(0, 0);
}

void
xhci_alarm(unsigned usec, const char *site)
{
	(void)site;
	deadline = usec == 0 ? 0 : getticks() + micros_to_ticks(usec) + 1;
	set_clock();
}

/*===========================================================================*
 *    PCI                                                                    *
 *===========================================================================*/
/* EHCI: capabilities, then registers at CAPLENGTH. */
#define EHCI_CAPLENGTH		0x00
#define EHCI_HCSPARAMS		0x04
#define   HCS_N_CC(v)		(((v) >> 12) & 0xf)
#define EHCI_HCCPARAMS		0x08
#define   HCC_EECP(v)		(((v) >> 8) & 0xff)
#define EHCI_USBCMD		0x00
#define   EHCI_RUN		0x1
#define   EHCI_RESET		0x2
#define EHCI_USBSTS		0x04
#define   EHCI_HALTED		0x1000
#define EHCI_USBINTR		0x08
#define EHCI_CONFIGFLAG		0x40

/* Its legacy capability, in configuration space. */
#define LEGSUP_ID		0x01
#define LEGSUP_BIOS		0x00010000
#define LEGSUP_OS_BYTE		3
#define LEGCTLSTS		4

static vir_bytes
map_bar(int devind, const char *name)
{
	uint64_t base;
	uint32_t size;
	void *regs;
	int r, ioflag;

	pci_reserve(devind);
	if ((r = pci_get_bar64(devind, PCI_BAR, &base, &size, &ioflag)) != OK ||
	    ioflag || base == 0 || size < 0x80) {
		log_warn(&xhci_log, "%s: no registers to map (%d)\n", name, r);
		return 0;
	}
	regs = vm_map_phys(SELF, (void *)(uintptr_t)base, size);
	if (regs == MAP_FAILED) {
		log_warn(&xhci_log, "%s: cannot map the registers\n", name);
		return 0;
	}
	if (xhci_rd((vir_bytes)regs, 0) == 0xffffffff) {
		log_warn(&xhci_log, "%s: does not answer\n", name);
		return 0;
	}
	return (vir_bytes)regs;
}

/*
 * An EHCI that shares its connectors with other controllers is made to give
 * them all up: after a reset they are the others' until it is told otherwise.
 * One that shares with nobody has a hub inside for slow devices and is left
 * as it is - nothing here would take over from it.
 *
 * The firmware goes first, and must not be left driving a controller it has
 * been told nothing about.
 */
static void
ehci_let_go(int devind, const char *name)
{
	vir_bytes regs;
	unsigned op, eecp, ms, guard;
	uint32_t v = 0;

	if ((regs = map_bar(devind, name)) == 0)
		return;
	if (HCS_N_CC(xhci_rd(regs, EHCI_HCSPARAMS)) == 0) {
		log_info(&xhci_log, "%s: an EHCI on its own; left alone\n",
		    name);
		return;
	}

	eecp = HCC_EECP(xhci_rd(regs, EHCI_HCCPARAMS));
	for (guard = 0; eecp >= 0x40 && guard < 48; guard++) {
		v = pci_attr_r32(devind, eecp);
		if ((v & 0xff) == LEGSUP_ID)
			break;
		eecp = (v >> 8) & 0xff;
	}
	if (eecp >= 0x40 && (v & 0xff) == LEGSUP_ID) {
		if (v & LEGSUP_BIOS) {
			pci_attr_w8(devind, eecp + LEGSUP_OS_BYTE, 1);
			for (ms = 0; ms < 1000; ms++) {
				if (!(pci_attr_r32(devind, eecp) & LEGSUP_BIOS))
					break;
				micro_delay(1000);
			}
			if (ms == 1000) {
				log_warn(&xhci_log, "%s: the firmware did not "
				    "let go; taking it\n", name);
				pci_attr_w8(devind, eecp + 2, 0);
			}
		}
		pci_attr_w32(devind, eecp + LEGCTLSTS, 0);
	}

	op = xhci_rd(regs, EHCI_CAPLENGTH) & 0xff;
	xhci_wr(regs, op + EHCI_USBINTR, 0);
	xhci_wr(regs, op + EHCI_USBCMD,
	    xhci_rd(regs, op + EHCI_USBCMD) & ~EHCI_RUN);
	for (ms = 0; ms < 20 &&
	    !(xhci_rd(regs, op + EHCI_USBSTS) & EHCI_HALTED); ms++)
		micro_delay(1000);
	xhci_wr(regs, op + EHCI_USBCMD, EHCI_RESET);
	for (ms = 0; ms < 250 &&
	    (xhci_rd(regs, op + EHCI_USBCMD) & EHCI_RESET); ms++)
		micro_delay(1000);
	xhci_wr(regs, op + EHCI_CONFIGFLAG, 0);

	log_info(&xhci_log, "%s: the EHCI's connectors are its companions' "
	    "now\n", name);
}

static int
find_controllers(void)
{
	struct { int devind, ehci, irq; char name[24]; } dev[16];
	struct ohci_hc *hc;
	endpoint_t pci;
	uint16_t vid, did;
	unsigned i, n = 0, nohci = 0;
	int r, devind;

	/* pci_init() panics without the server, and RS would try again. */
	if (ds_retrieve_label_endpt("pci", &pci) != OK) {
		log_warn(&xhci_log, "no PCI server is running\n");
		return ENXIO;
	}
	pci_init();

	for (r = pci_first_dev(&devind, &vid, &did); r > 0 && n < 16;
	    r = pci_next_dev(&devind, &vid, &did)) {
		if (pci_attr_r8(devind, PCI_BCR) != 0x0c ||
		    pci_attr_r8(devind, PCI_SCR) != 0x03)
			continue;
		switch (pci_attr_r8(devind, PCI_PIFR)) {
		case 0x10:	dev[n].ehci = 0; nohci++; break;
		case 0x20:	dev[n].ehci = 1; break;
		default:	continue;
		}
		dev[n].devind = devind;
		snprintf(dev[n].name, sizeof(dev[n].name), "%s",
		    pci_slot_name(devind));
		n++;
	}
	if (nohci == 0) {
		log_debug(&xhci_log, "no such controller\n");
		return ENXIO;
	}

	/* The EHCIs first: their ports are then there to be found. */
	for (i = 0; i < n; i++)
		if (dev[i].ehci)
			ehci_let_go(dev[i].devind, dev[i].name);

	for (i = 0; i < n && ohci_nhcs < OHCI_MAX_HCS; i++) {
		if (dev[i].ehci)
			continue;
		hc = &ohci_hc[ohci_nhcs];
		memset(hc, 0, sizeof(*hc));
		if ((hc->regs = map_bar(dev[i].devind, dev[i].name)) == 0)
			continue;
		strlcpy(hc->name, dev[i].name, sizeof(hc->name));
		r = pci_attr_r8(dev[i].devind, PCI_ILR);
		hc->irq = r == 0 || r == PCI_ILR_UNKNOWN ? -1 : r;

		if (ohci_hc_start(hc) != OK) {
			ohci_hc_stop(hc);
			continue;
		}
		hc->first_port = xhci.nports;
		if (hc->first_port + hc->nports > XHCI_MAX_PORTS)
			hc->nports = XHCI_MAX_PORTS - hc->first_port;
		xhci.nports += hc->nports;
		ohci_nhcs++;
		log_info(&xhci_log, "%s: ohci %x.%x, ports %u..%u, irq %d\n",
		    hc->name, (xhci_rd(hc->regs, OHCI_REVISION) >> 4) & 0xf,
		    xhci_rd(hc->regs, OHCI_REVISION) & 0xf, hc->first_port + 1,
		    hc->first_port + hc->nports, hc->irq);
	}
	return ohci_nhcs > 0 ? OK : ENXIO;
}

/*
 * A controller's interrupt, tried out before it is relied on.
 *
 * These have a wire and not a message, and which line of the interrupt
 * controller the wire ends at is what the firmware wrote down - for an
 * operating system that uses it that way, which few have for years.  So the
 * controller is asked to interrupt at every frame, a thousand times a second,
 * and if that is not heard it is looked at by the clock: a mouse moves a
 * hundred times a second instead of every eight milliseconds.
 *
 * The line may be shared, which is why one interrupt is not proof.
 */
static void
try_interrupt(struct ohci_hc *hc, int bit)
{
	message m;
	clock_t end;
	int st, r, heard = 0;

	hc->polled = 1;
	if (!use_irq || hc->irq < 0)
		return;

	hc->irq_hook = bit;		/* the notification's bit */
	if ((r = sys_irqsetpolicy(hc->irq, 0, &hc->irq_hook)) != OK ||
	    (r = sys_irqenable(&hc->irq_hook)) != OK) {
		log_warn(&xhci_log, "%s: cannot take line %d (%d)\n", hc->name,
		    hc->irq, r);
		return;
	}

	xhci_wr(hc->regs, OHCI_INTENABLE, INT_MIE | INT_SF);
	end = getticks() + micros_to_ticks(100000) + 1;
	sys_setalarm(end - getticks(), 0);
	while (heard < 5 && getticks() < end) {
		if (sef_receive_status(ANY, &m, &st) != OK)
			break;
		if (!is_ipc_notify(st))
			xhci_defer(&m, st);
		else if (_ENDPOINT_P(m.m_source) == HARDWARE &&
		    (m.m_notify.interrupts & (1ULL << bit))) {
			heard++;
			xhci_wr(hc->regs, OHCI_INTSTATUS, INT_SF);
			(void)sys_irqenable(&hc->irq_hook);
		}
	}
	xhci_wr(hc->regs, OHCI_INTDISABLE, INT_SF);
	sys_setalarm(0, 0);

	if (heard < 5) {
		log_warn(&xhci_log, "%s: line %d is silent; looking at the "
		    "controller by the clock\n", hc->name, hc->irq);
		xhci_wr(hc->regs, OHCI_INTDISABLE, INT_MIE);
		(void)sys_irqrmpolicy(&hc->irq_hook);
		return;
	}
	hc->polled = 0;
	xhci_wr(hc->regs, OHCI_INTENABLE,
	    INT_MIE | INT_WDH | INT_RHSC | INT_UE);
}

static void
interrupt(uint64_t bits)
{
	unsigned i;

	xhci_n_irq++;
	(void)xhci_events_drain(0, NULL, 0);
	for (i = 0; i < ohci_nhcs; i++)
		if (!ohci_hc[i].polled && (bits & (1ULL << i)))
			(void)sys_irqenable(&ohci_hc[i].irq_hook);
}

static void
ohci_signal(int signo)
{
	unsigned i;

	if (signo != SIGTERM)
		return;
	for (i = 0; i < ohci_nhcs; i++)
		ohci_hc_stop(&ohci_hc[i]);
	exit(0);
}

static int
ohci_init(int type, sef_init_info_t *info)
{
	unsigned i;
	int r;

	(void)type;
	(void)info;

	if ((r = ohci_hc_init()) != OK || (r = find_controllers()) != OK)
		return r;
	for (i = 0; i < ohci_nhcs; i++) {
		try_interrupt(&ohci_hc[i], (int)i);
		polling |= ohci_hc[i].polled;
	}
	xhci.irq_ok = 1;	/* somebody always wakes the main loop */

	/*
	 * What is plugged in is news like any other.  It has had its tenth of
	 * a second to appear by now - the ports have power since they were
	 * found - and what is slower than that interrupts.
	 */
	micro_delay(100000);
	for (i = 0; i < xhci.nports; i++) {
		xhci.port_major[i] = 2;
		if (xhci_portsc(i) & XHCI_PORTSC_CCS)
			xhci.port_news |= 1u << i;
	}
	while (xhci.port_news != 0)
		xhci_root_ports();
	set_clock();
	return OK;
}

int
main(int argc, char *argv[])
{
	message m;
	int st, r;
	long v;

	env_setargs(argc, argv);
	if (env_parse("log", "d", 0, &v, LEVEL_NONE, LEVEL_TRACE) == EP_SET)
		xhci_log.log_level = (int)v;
	if (env_parse("irq", "d", 0, &v, 0, 1) == EP_SET)
		use_irq = (int)v;

	sef_setcb_init_fresh(ohci_init);
	sef_setcb_signal_handler(ohci_signal);
	sef_startup();

	for (;;) {
		if ((r = sef_receive_status(ANY, &m, &st)) != OK)
			panic("sef_receive failed: %d", r);

		if (is_ipc_notify(st)) {
			if (_ENDPOINT_P(m.m_source) == HARDWARE)
				interrupt(m.m_notify.interrupts);
			else if (_ENDPOINT_P(m.m_source) == CLOCK) {
				(void)xhci_events_drain(0, NULL, 0);
				if (deadline != 0 && getticks() >= deadline) {
					xhci_n_alarm++;
					deadline = 0;
					xhci_urb_tick();
				}
				set_clock();
			} else
				continue;
		} else if (m.m_type >= USB_RQ_INIT && m.m_type <= USB_REPLY)
			xhci_urb_message(&m);
		else
			log_debug(&xhci_log, "unexpected message 0x%x from "
			    "%d\n", m.m_type, m.m_source);
		run_deferred();
	}
	return 0;
}
