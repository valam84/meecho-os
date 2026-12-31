#ifndef _XHCI_H
#define _XHCI_H

#include <minix/drivers.h>
#include <minix/log.h>

/*
 * The USB host controller of the RK3566/RK3568, and so of the BIGTREETECH
 * CB2: an xHCI 1.1 inside a Synopsys DWC3 3.0a, with Rockchip glue around
 * that.  One driver for all speeds, which is what xHCI is for - the SoC
 * also has two EHCI and two OHCI, and this driver does not touch them.
 *
 * Why a new driver rather than the USB stack already in the tree.  The
 * client half of that stack speaks URBs and does not know what controller
 * is underneath, so usb_hub and usb_storage are kept and will be served
 * from here.  The server half does not fit at all: its HCD interface is
 * per-transaction (setup_stage, rx_stage, in_data_stage), which is the
 * MUSB model where the processor drives every phase, while xHCI runs the
 * transaction itself off a ring and hands out addresses with its own
 * command.  Its own header says "only one port for each driver".  So this
 * is written next to it, the way GICv3 was written next to GICv2.
 *
 * The parts, split by what each one talks to:
 *
 *   xhci_find.c  the device tree: the core, and which glue wraps it
 *   xhci_rk.c    Rockchip's glue: power domain, clocks, resets, PHY
 *   xhci_qcom.c  Qualcomm's glue, dwc3_ecm's files: the block as the boot
 *                loader left it
 *   xhci_pci.c   a PC's: found on the PCI bus, taken from the firmware;
 *                instead of the four files around it here
 *   xhci_dwc3.c  the DWC3 core around the xHCI: its mode, its PHY interface
 *   xhci_mem.c   memory both of them use, and the rings laid out in it
 *   xhci_ring.c  the structures the controller and the driver share
 *   xhci_dev.c   one device: its slot, contexts, endpoints, transfers
 *   xhci_tree.c  the devices together: which hangs off which hub, and
 *                which client driver each one is for
 *   xhci_urb.c   the URB protocol the client drivers speak
 *   xhci.c       the controller and the driver's own life
 *
 * The glue is in no Synopsys or xHCI document and was read out of a
 * working system before it was written; the recipe and the numbers are in
 * port/cb2-usb/registers.md, the snapshots in port/cb2-usb/reference*.txt.
 */

#define XHCI_MAX_RESETS		4
#define XHCI_MAX_PORTS		32	/* a PC's chipset has up to 26 */

/*
 * How many devices the driver keeps, root ports and hubs together.  It was
 * XHCI_MAX_PORTS, one entry per root port, which was a count of the wrong
 * thing as soon as a hub was driven: on the CB2 the one root port carries
 * the Terminus hub, a keyboard, a mouse and a flash drive, and a USB-C dock
 * behind the hub is a hub of its own with an Ethernet chip, a card reader
 * and whatever is plugged into its ports.  Thirty-two behind hubs is that
 * twice over plus a margin; an entry is a few hundred bytes until a device
 * takes it.
 * Entries below XHCI_MAX_PORTS stay the root ports' own (xhci.c puts the
 * device on root port p at entry p); devices behind hubs take the rest.
 */
#define XHCI_MAX_DEVS		64

/*
 * The page the controller counts in.  PAGESIZE in its own register says 4
 * KiB on this part, and every array and ring below is allocated one page:
 * that satisfies the 64-byte alignment and the 64 KiB boundary rule at
 * once, since a page-aligned 4 KiB page can straddle neither.
 */
#define XHCI_PAGE		4096

/*
 * Cache maintenance covers whole lines, and a range that ends inside a line
 * is not shortened but LENGTHENED - by the kernel, into a write-back of
 * that line first (the NetBSD bus_dma rule, for the half-line that holds
 * somebody else's bytes).  After a DMA read that is exactly wrong: the
 * processor's copy of the line, fetched before the controller wrote, lands
 * on top of what it wrote.  On the board a 13-byte status block came back
 * as the bytes that were there before - "CSW tag mismatch" - on one chunk
 * in forty, only when the invalidate was cut to the transfer's length.  So
 * every range this driver hands to the cache is rounded up to lines; the
 * buffers are page-aligned and nobody else lives in them.  128 is more
 * than the line of this part (64), and that is the safe direction.
 */
#define XHCI_CACHE_LINE		128
#define XHCI_CACHE_ROUND(n)	(((n) + XHCI_CACHE_LINE - 1) & ~(size_t)(XHCI_CACHE_LINE - 1))

/*
 * A transfer request block: four words, and the last one carries both the
 * type and the cycle bit that says whose turn it is.
 */
struct xhci_trb {
	uint32_t p0;
	uint32_t p1;
	uint32_t status;
	uint32_t control;
};

/*
 * A ring of TRBs: one page, the last entry a Link back to the start.  The
 * command ring and every transfer ring are the same shape, and share the
 * code that walks them - which is not tidiness but insurance, since the
 * wrap is where this driver's first real defect was.
 */
struct xhci_ring {
	vir_bytes v;
	phys_bytes p;
	unsigned slots;
	unsigned enq;			/* where the driver writes next */
	unsigned cycle;			/* and with which cycle bit */
};

/*
 * One endpoint of a device, and the ring the driver hands it work on.
 *
 * The controller numbers endpoints differently from USB itself: what USB
 * calls endpoint N in a direction is "device context index" 2N (out) or
 * 2N+1 (in), with the control endpoint at 1.  That number is the index
 * into the device context, the doorbell to ring, and the bit to set when
 * asking for the endpoint to be configured - so it is worked out once and
 * kept, rather than recomputed at three sites that could disagree.
 */
struct xhci_ep {
	unsigned dci;			/* 0 when this entry is unused */
	unsigned num;			/* the number USB gives it */
	int dir_in;
	unsigned type;			/* the xHCI endpoint type */
	unsigned max_packet;		/* bytes per packet, bits 10:0 */
	unsigned mult;			/* extra packets per microframe, HS */
	unsigned interval;		/* bInterval, as the descriptor says */
	int halted;			/* stopped on an error; reset first */
	unsigned iface;			/* the interface it belongs to */
	unsigned alt;			/* and in which alternate setting */
	struct xhci_ring ring;
};

#define XHCI_MAX_EPS		8

/*
 * What each interface of the configuration says it is.  The first one's
 * class was enough while the devices were a hub and a flash drive; a
 * keyboard is told apart by subclass and protocol as well (3/1/1, the
 * boot keyboard), and often not on its first interface - a receiver with
 * a keyboard and a mouse behind it is two interfaces of class 3.
 */
#define XHCI_MAX_IFACES		8

struct xhci_iface {
	uint8_t num;
	uint8_t class;
	uint8_t subclass;
	uint8_t protocol;
};

/*
 * The buffer a device's transfers go through, and so the most one transfer
 * can carry.  256 KiB, because the cost of a chunk on this system is
 * mostly fixed - three transfers and the client's hand-offs around them,
 * about 1.8 ms whatever the size - while the wire moves 64 KiB in 2 ms:
 * 32 KiB chunks read a flash drive at 15 MB/s, 64 KiB at 17, and the
 * drive itself gives 22 to Linux.  A TRB carries at most 64 KiB, so a
 * transfer of this size is up to five chained entries (XHCI_TD_MAX_TRBS).
 */
#define XHCI_DEV_BUF		(256 * 1024)

/*
 * A device the controller has given a slot to - on a root port, or behind
 * a hub.  The difference is written in two fields: the route string, which
 * says which port of which hub to walk, and the transaction translator,
 * which a slow device behind a fast hub is reached through.
 */
struct xhci_device {
	unsigned slot;			/* 0 when this entry is unused */
	/*
	 * The name the client drivers know this device by (USB_DEV_ID), and
	 * the one their requests and a hub's news carry.  It is not the slot
	 * number: the controller gives a slot that was disabled to the next
	 * device that asks, and a dock pulled out and plugged in again gets
	 * the same slots back.  A request still in flight for the old hub -
	 * a poll of its ports that its driver had not yet heard was pointless
	 * - would then land on the new one and be answered as if nothing had
	 * happened.  So the name is never given twice (xhci_tree.c).
	 */
	unsigned id;
	unsigned port;			/* the root hub port, counting from 0 */
	unsigned speed;			/* the PORTSC speed identifier */
	unsigned max_packet0;
	unsigned config;		/* the configuration that was set */
	unsigned interfaces;		/* a bit per interface number it has */
	unsigned class;			/* what the device says it is */
	unsigned iface_class;		/* and what its first interface says */
	struct xhci_iface iface[XHCI_MAX_IFACES];	/* alternate 0 of each */
	unsigned niface;
	int announced;			/* the drivers have been told about it */

	vir_bytes in_ctx;		/* the input context for commands */
	phys_bytes in_ctx_phys;
	vir_bytes dev_ctx;		/* the context the controller keeps */
	phys_bytes dev_ctx_phys;
	struct xhci_ring ep0;		/* the control endpoint's ring */
	int ep0_halted;			/* a request stalled; reset first */

	vir_bytes buf;			/* the transfer buffer */
	phys_bytes buf_phys;

	/*
	 * Where this device hangs.  A device on a root port has route 0 and
	 * tier 0; one behind a hub carries that hub's route plus its own
	 * port number, four bits per tier, which is how the controller
	 * finds it without the driver addressing anything.
	 */
	unsigned route;
	unsigned tier;
	unsigned hub_id;		/* the hub it hangs off; 0: a root port */
	unsigned hub_port;		/* and which of the hub's ports */

	/*
	 * The transaction translator a low- or full-speed device is reached
	 * through: the nearest HIGH-speed hub above it, and the port of that
	 * hub the way down goes through - not the hub the device hangs off.
	 * The two are the same until there is a full-speed hub in between,
	 * which has no translator of its own and passes its devices' traffic
	 * up as it came (USB 2.0, 11.14; Linux's usb_alloc_dev() inherits
	 * udev->tt the same way).  Zero for a high-speed device and for
	 * anything with no high-speed hub above it.
	 */
	unsigned tt_slot;
	unsigned tt_port;

	/*
	 * The endpoints, by entry; an entry whose dci is 0 is free.  neps
	 * is how far the table has ever been used, not how many are in it:
	 * an alternate setting that goes away frees its entries in place,
	 * because a transfer waiting on another interface's endpoint holds
	 * a pointer to its entry.
	 */
	struct xhci_ep ep[XHCI_MAX_EPS];
	unsigned neps;

	/*
	 * The configuration descriptor as it was read, for SET_INTERFACE:
	 * the endpoints of an alternate setting are told to the controller
	 * when a driver chooses it (xhci_set_interface()).  A CDC Ethernet
	 * device's data interface has none in alternate 0 and its bulk pair
	 * in alternate 1.
	 */
	uint8_t *cfg;
	unsigned cfg_len;
	uint8_t alt[32];		/* each interface's current setting */
};

struct xhci_glue;

/*
 * What the tree says about the DWC3 core itself - the properties of the
 * "snps,dwc3" node that Linux's dwc3 core driver reads, as opposed to the
 * SoC's glue around it.  The core is the same 3.00a on the CB2 and on the
 * Mi Pad 4; how its PHY interface is wired is not, and the tree says it.
 */
#define XHCI_PHY_UNSET		0	/* no phy_type: leave the core's */
#define XHCI_PHY_UTMI		1	/* "utmi": 8 bits */
#define XHCI_PHY_UTMI_WIDE	2	/* "utmi_wide": 16 bits */

#define XHCI_Q_DIS_U2_SUSPHY	0x1	/* snps,dis_u2_susphy_quirk */
#define XHCI_Q_DIS_ENBLSLPM	0x2	/* snps,dis_enblslpm_quirk */
#define XHCI_Q_DIS_U2_FREECLK	0x4	/* snps,dis-u2-freeclk-exists-quirk */

/* Everything the device tree said about this controller. */
struct xhci_devinfo {
	const struct xhci_glue *glue;	/* the SoC's wrapper around it */
	char node[32];			/* the core's node name */
	char dr_mode[16];		/* "" when the tree says none */
	int phy_type;			/* XHCI_PHY_ */
	unsigned quirks;		/* XHCI_Q_ */

	phys_bytes base;		/* the controller: xHCI and DWC3 */
	size_t size;
	int irq;			/* -1 when the tree names none */

	phys_bytes cru_base;		/* clocks and resets */
	size_t cru_size;
	unsigned reset_id[XHCI_MAX_RESETS];
	unsigned nresets;

	phys_bytes pmu_base;		/* the power domain the xHCI is in */
	size_t pmu_size;
	int power_domain;		/* -1 when the tree names none */

	/*
	 * The PHY, which is three things in two register blocks: the
	 * analogue part at the node's own address, the logical part in a
	 * separate syscon the node points at with "rockchip,usbgrf", and a
	 * reference clock that lives in the PMU's clock controller rather
	 * than in the main one.  Two blocks with similar offsets is the
	 * trap here; see port/cb2-usb/registers.md.
	 */
	phys_bytes phy_base;
	size_t phy_size;
	phys_bytes usbgrf_base;
	size_t usbgrf_size;
	phys_bytes pmucru_base;
	size_t pmucru_size;
	int phy_port;			/* 0 the OTG port, 1 the host port */
	int phy_unit;			/* 0 or 1: which of the SoC's two */

	/*
	 * How the core names its PHY, kept for the glue to resolve: "phys"
	 * points at a port of a PHY, "extcon" at a whole PHY.
	 */
	uint32_t reset_phandle;
	uint32_t phy_phandle[3];
	unsigned nphy_phandles;
};

/*
 * The SoC's wrapper around the core: a file each (xhci_rk.c, xhci_qcom.c)
 * and a line in the table of xhci_find.c, matched by the compatible string
 * of the core's node or of its parent - never a test of which board this
 * is.  Everything the wrapper has that the core does not - power domains,
 * clocks, resets, the PHY - is the glue's; what the core has is
 * xhci_dwc3.c's.
 */
struct xhci_glue {
	const char *compatible;
	/* The rest of the tree: the wrapper's blocks.  OK or ENXIO. */
	int (*find)(const void *dtb, struct xhci_devinfo *info);
	/*
	 * Map xhci.regs and everything else, power, clock and reset what the
	 * core needs, so that it can be spoken to.  OK, or why not.
	 */
	int (*up)(void);
	/* The core around the xHCI, xhci_dwc3_init(); NULL for a bare one. */
	int (*core)(void);
	/* After the core is in host mode: the wrapper's own host bits. */
	void (*host)(void);
	/* The glue's registers against the reference, after the xHCI is up. */
	void (*report)(void);
	/* Going down, after the controller is halted and reset. */
	void (*down)(void);
};

extern const struct xhci_glue xhci_rk_glue;	/* xhci_rk.c */
extern const struct xhci_glue xhci_qcom_glue;	/* xhci_qcom.c */

struct xhci {
	struct xhci_devinfo info;

	vir_bytes regs;			/* mapped register blocks */
	vir_bytes cru;
	vir_bytes pmucru;
	vir_bytes pmu;
	vir_bytes phy;
	vir_bytes usbgrf;

	/*
	 * The interrupt, and what is known about whether it works.  Kept
	 * the way sdmmc keeps it, and for the reason written there: a line
	 * that misbehaves is a thing to notice once and route around, not
	 * to rediscover on every transfer.
	 */
	int irq_line;
	int irq_hook;
	int irq_ok;			/* the kernel armed it */
	int irq_dead;			/* ...and it then proved useless */

	/* What the controller said about itself, read once at init. */
	unsigned caplength;		/* where the operational block is */
	unsigned rtsoff;		/* and the runtime one */
	unsigned dboff;			/* and the doorbells */
	unsigned hciversion;
	unsigned nslots;
	unsigned nports;
	unsigned nintrs;
	unsigned context_size;		/* 32 or 64 bytes */
	unsigned scratchpad_bufs;
	int ac64;			/* 64-bit addressing; 0 on this part */
	unsigned xecp;			/* extended capabilities, byte offset */
	uint32_t dwc3_id;		/* GSNPSID */

	/*
	 * Which USB version each port speaks, from the extended
	 * capabilities - the only place the tree or the registers state it.
	 * Zero means the capability named no protocol for that port, and a
	 * port nobody claims is one this driver leaves alone.
	 */
	unsigned char port_major[XHCI_MAX_PORTS];

	/* The structures shared with the controller (xhci_ring.c). */
	vir_bytes dcbaa;		/* device context base address array */
	phys_bytes dcbaa_phys;
	vir_bytes spad_arr;		/* scratchpad buffer array */
	phys_bytes spad_arr_phys;
	vir_bytes spad;			/* and the scratchpad itself */
	phys_bytes spad_phys;
	size_t spad_size;

	struct xhci_ring cmd;		/* the command ring */

	vir_bytes erst;			/* the event ring segment table */
	phys_bytes erst_phys;
	vir_bytes event;		/* and its one segment */
	phys_bytes event_phys;
	unsigned event_slots;
	unsigned event_deq;		/* where the driver reads next */
	unsigned event_cycle;		/* and which cycle bit means "mine" */

	struct xhci_device dev[XHCI_MAX_DEVS];
	unsigned last_id;		/* the last device name given out */

	/*
	 * Root ports the controller said changed (Port Status Change
	 * events), a bit each, not yet looked at.  The events are taken off
	 * the ring wherever it is drained - often inside somebody's transfer
	 * - and what they mean is done later, from the main loop, when no
	 * transfer is running (xhci_root_ports()).
	 */
	unsigned port_news;

	/*
	 * Attempts at the device now on each root port that failed.  A device
	 * that cannot be enumerated would otherwise be tried for ever - every
	 * failure resets the port, and the reset is news again - and the
	 * screen of a machine whose console is its screen fills with it.
	 * Cleared when the port is found empty.
	 */
	unsigned char port_tries[XHCI_MAX_PORTS];
};

/* How many times a device on a root port is tried before it is left. */
#define XHCI_PORT_TRIES		3

extern struct xhci xhci;
extern struct log xhci_log;

/* xhci_find.c */
int xhci_find(struct xhci_devinfo *info, int skip);

/* xhci_dwc3.c: the core, whatever wraps it. */
int xhci_dwc3_init(void);
void xhci_dwc3_set_mode(unsigned prtcapdir);

/* xhci_ring.c */
int xhci_dma_alloc(void);
void xhci_dma_free(void);
void *xhci_alloc_dma(size_t size, phys_bytes *phys, const char *what);
void xhci_cache(int op, void *addr, size_t len, const char *what);
extern unsigned long xhci_t_cache, xhci_n_cache;
extern unsigned long xhci_t_poll, xhci_n_poll;
extern unsigned long xhci_t_setup, xhci_t_wire, xhci_n_wire;
extern unsigned long xhci_t_small, xhci_n_small;
extern unsigned long xhci_n_irq, xhci_n_alarm;
int xhci_ring_setup(struct xhci_ring *r, const char *what);
phys_bytes xhci_ring_push(struct xhci_ring *r, uint32_t p0, uint32_t p1,
	uint32_t status, uint32_t control);
void xhci_ring_free(struct xhci_ring *r);
int xhci_start(void);
void xhci_halt(void);
int xhci_cmd(uint32_t p0, uint32_t p1, uint32_t status, uint32_t control,
	struct xhci_trb *ev);
int xhci_cmd_noop(void);
int xhci_cmd_noop_quiet(void);
int xhci_port_reset(unsigned port);
int xhci_events_drain(unsigned usec, struct xhci_trb *want,
	unsigned want_type);
void xhci_alarm(unsigned usec, const char *site);
int xhci_alarm_fired(const char *where);
void xhci_irq_ack(void);
void xhci_event_handled(void);
void xhci_interrupt(void);

/* xhci_dev.c */
int xhci_device_attach(unsigned port, struct xhci_device *dev);
void xhci_device_free(struct xhci_device *dev);
int xhci_control(struct xhci_device *dev, uint8_t request_type,
	uint8_t request, uint16_t value, uint16_t index, uint16_t length,
	unsigned *actual);
int xhci_device_attach_hub(struct xhci_device *hub, unsigned hubport,
	unsigned speed, struct xhci_device *dev);
struct xhci_ep *xhci_device_ep(struct xhci_device *dev, unsigned num,
	int dir_in);
int xhci_set_interface(struct xhci_device *dev, unsigned iface,
	unsigned alt);
int xhci_transfer(struct xhci_device *dev, struct xhci_ep *ep, size_t length,
	unsigned *actual);
/*
 * A transfer descriptor, as the party waiting for its event needs to see
 * it: which TRBs it was made of and how much data each carried.  The
 * event that says how much arrived may name any of them - see
 * xhci_td_event() - so a waiter that knows only the last TRB is wrong
 * about every short answer.  Three is what a control transfer takes;
 * a bulk transfer takes one, or two when its buffer crosses 64 KiB.
 */
#define XHCI_TD_MAX_TRBS	5

struct xhci_td {
	unsigned n;
	phys_bytes trb[XHCI_TD_MAX_TRBS];
	unsigned off[XHCI_TD_MAX_TRBS];	/* data bytes before this TRB */
	unsigned len[XHCI_TD_MAX_TRBS];	/* data bytes in it; 0 = no data */
	unsigned length;		/* what was asked for */
	unsigned actual;		/* what has been accounted for */
	int short_seen;			/* and the answer is now final */
};

phys_bytes xhci_transfer_start(struct xhci_device *dev, struct xhci_ep *ep,
	size_t length, struct xhci_td *td);
phys_bytes xhci_transfer_start_buf(struct xhci_device *dev,
	struct xhci_ep *ep, vir_bytes buf, phys_bytes buf_phys, size_t length,
	struct xhci_td *td);
int xhci_ep_reset(struct xhci_device *dev, struct xhci_ep *ep);
int xhci_ep0_reset(struct xhci_device *dev);
int xhci_cc_halts(unsigned cc);
phys_bytes xhci_control_start(struct xhci_device *dev, uint8_t request_type,
	uint8_t request, uint16_t value, uint16_t index, uint16_t length,
	struct xhci_td *td);
int xhci_td_event(struct xhci_td *td, const struct xhci_trb *ev,
	unsigned *actual, unsigned *cc);
void xhci_doorbell(struct xhci_device *dev, unsigned target);
uint32_t xhci_portsc(unsigned port);
void xhci_portsc_set(unsigned port, uint32_t v);
void xhci_say_state(void);

/* xhci_tree.c */
unsigned xhci_new_id(void);
struct xhci_device *xhci_device_by_id(unsigned id);
struct xhci_device *xhci_hub_by_id(unsigned id);
int xhci_wants(const struct xhci_device *dev, const char *driver);
int xhci_wanted(const struct xhci_device *dev);
void xhci_device_remove(struct xhci_device *dev);
void xhci_root_ports(void);

/* What a hub driver says about one of its ports (USB_INFO_TYPE). */
#define XHCI_HUB_LOW		0
#define XHCI_HUB_FULL		1
#define XHCI_HUB_HIGH		2
#define XHCI_HUB_GONE		3
struct xhci_device *xhci_hub_port(struct xhci_device *hub, unsigned port,
	unsigned news);

/* xhci_urb.c */
void xhci_urb_message(message *m);
void xhci_urb_announce(struct xhci_device *dev);
void xhci_urb_stats(unsigned every);
int xhci_urb_transfer_event(const struct xhci_trb *ev);
int xhci_urb_busy(void);
void xhci_urb_tick(void);
void xhci_urb_device_gone(struct xhci_device *dev);

/* xhci.c */
void xhci_defer(message *m, int ipc_status);

/* Register access; every block is reached the same way. */
static inline uint32_t
xhci_rd(vir_bytes block, unsigned off)
{
	return *(volatile uint32_t *)(block + off);
}

static inline void
xhci_wr(vir_bytes block, unsigned off, uint32_t val)
{
	*(volatile uint32_t *)(block + off) = val;
}

static inline struct xhci_trb *
trb_at(vir_bytes ring, unsigned i)
{
	return (struct xhci_trb *)(ring + i * sizeof(struct xhci_trb));
}

static inline phys_bytes
trb_phys(phys_bytes ring, unsigned i)
{
	return ring + i * sizeof(struct xhci_trb);
}

/*
 * Rockchip's control registers carry their own write mask in the top half:
 * the write says which bits of the bottom half it means.  So none of the
 * glue is read-modify-write, and none of it can lose a neighbouring field
 * to whoever else writes the same register.
 */
static inline uint32_t
rk_hiword(uint32_t value, uint32_t mask, unsigned shift)
{
	return ((mask << shift) << 16) | ((value & mask) << shift);
}

#endif /* _XHCI_H */
