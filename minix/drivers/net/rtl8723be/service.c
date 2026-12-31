/* SPDX-License-Identifier: BSD-2-Clause */
#include <minix/drivers.h>
#include <minix/netdriver.h>
#include <minix/param.h>
#include <minix/vm.h>
#include <machine/pci.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <openssl/crypto.h>
#include "rtl.h"

#define BAR_SIZE 0x2000
#define QUEUE 32
static struct rtl card;
static uint8_t *regs;
static int dev = -1, hook, installed;
static uint8_t fw[RTL_FW_SIZE];
static struct packet {
	size_t len;
	uint8_t data[RTL_ETH];
} packets[QUEUE];
static unsigned head, queued;
static int linked;
static unsigned interrupts, networks;

/* printf() of a service started from a shell goes nowhere; this reaches the
 * console, the screen's included. */
static void __printflike(1, 2)
say(const char *fmt, ...)
{
	char line[160];
	va_list ap;

	va_start(ap, fmt);
	(void)vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	(void)sys_diagctl_diag(line, strlen(line));
}

static uint32_t
mm_read(unsigned r, unsigned width)
{
	if (width == 1)
		return *(volatile uint8_t *)(regs + r);
	if (width == 2)
		return *(volatile uint16_t *)(regs + r);
	return *(volatile uint32_t *)(regs + r);
}

static void
mm_write(unsigned r, unsigned width, uint32_t v)
{
	if (width == 1)
		*(volatile uint8_t *)(regs + r) = v;
	else if (width == 2)
		*(volatile uint16_t *)(regs + r) = v;
	else
		*(volatile uint32_t *)(regs + r) = v;
}

static void
delay_us(unsigned us)
{
	(void)micro_delay(us);
}

static int
read_all(int fd, uint8_t *buf, size_t n)
{
	ssize_t got;

	while (n) {
		got = read(fd, buf, n);
		if (got <= 0)
			return -1;
		n -= got;
		buf += got;
	}
	return 0;
}

static int
nonce(void *arg, uint8_t *buf, size_t n)
{
	int fd, r;

	(void)arg;
	if ((fd = open("/dev/random", O_RDONLY | O_NONBLOCK)) < 0)
		return -1;
	r = read_all(fd, buf, n);
	close(fd);
	return r;
}

static int
firmware(void)
{
	struct stat st;
	int fd, ok;

	fd = open("/etc/firmware/rtl8723befw_36.bin", O_RDONLY);
	if (fd < 0)
		return -1;
	ok = !fstat(fd, &st) && S_ISREG(st.st_mode) &&
	    st.st_size == sizeof(fw) && !read_all(fd, fw, sizeof(fw)) &&
	    rtl_verified(fw, sizeof(fw));
	close(fd);
	return ok ? 0 : -1;
}

/* Two lines, final newline required. A blank second line explicitly
 * selects an open network. Missing or malformed profiles fail closed. */
static int
profile(void)
{
	struct stat st;
	uint8_t buf[32 + 1 + 64 + 1], *pass;
	int fd, r = -1;
	size_t n;

	fd = open("/etc/rtl8723be.conf", O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
	if (fd < 0)
		return -1;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid ||
	    (st.st_mode & 077) || st.st_size < 3 || st.st_size > (off_t)sizeof(buf))
		goto out;
	n = st.st_size;
	if (read_all(fd, buf, n) || buf[n-1] != '\n' || memchr(buf, 0, n))
		goto out;
	buf[n-1] = 0;
	pass = memchr(buf, '\n', n - 1);
	if (!pass || pass == buf || pass - buf > 32)
		goto out;
	card.ssid_len = pass - buf;
	memcpy(card.ssid, buf, card.ssid_len);
	pass++;
	card.secure = !!*pass;
	if (!card.secure || !wpa_pmk(card.ssid, card.ssid_len,
	    (const char *)pass, card.pmk))
		r = 0;
out:
	OPENSSL_cleanse(buf, sizeof(buf));
	close(fd);
	return r;
}

static void
report(const struct wcn_bss *b)
{
	char name[33];
	unsigned i;

	for (i = 0; i < b->ssid_len; i++)
		name[i] = b->ssid[i] >= 32 && b->ssid[i] < 127 ? b->ssid[i] : '?';
	name[i] = 0;
	networks++;
	say("rtl8723be: channel %u  %d dBm  %s  %s\n", b->chan, b->rssi,
	    b->sec == WCN_SEC_OPEN ? "open" :
	    b->sec == WCN_SEC_WPA2_PSK || b->sec == WCN_SEC_WPA2_WPA3 ?
	    "WPA2-PSK" : "other", b->hidden ? "<hidden>" : name);
}

static void
deliver(const uint8_t *eth, size_t n)
{
	struct packet *p;

	if (queued == QUEUE || n > RTL_ETH) {
		netdriver_stat_iqdrop(1);
		return;
	}
	p = &packets[(head + queued++) % QUEUE];
	memcpy(p->data, eth, n);
	p->len = n;
	while (p->len < NDEV_ETH_PACKET_MIN)
		p->data[p->len++] = 0;
}

static void
master(void)
{
	pci_attr_w16(dev, PCI_CR, pci_attr_r16(dev, PCI_CR) | PCI_CR_MAST_EN);
	(void)pci_attr_r16(dev, PCI_CR);
}

/* Everything the next question would be about, for one photo of a screen. */
static void
survey(struct rtl *d)
{
	uint32_t air[16];

	rtl_air(d, air);
	say("rtl8723be: antenna %s: %u frames; air: cck %u ok %u bad %u false, "
	    "ofdm %u ok %u bad %u false, %u dropped\n",
	    d->aux ? "aux" : "main", d->heard[d->aux], air[6], air[7], air[5],
	    air[2], air[3], air[1], air[15]);
	say("rtl8723be: ring %u/%u, events %x, bb %x %x %x, switch %x %x, "
	    "rf %x %x\n", d->filled, d->reports, d->events,
	    d->read(0xcf0, 4), d->read(0xda0, 4), d->read(0xa60, 4),
	    d->read(0x948, 4), d->read(0x764, 4),
	    rtl_rf_read(d, 0x18), rtl_rf_read(d, 0xb0));
}

static void
stop(void)
{
	if (installed) {
		sys_irqdisable(&hook);
		sys_irqrmpolicy(&hook);
		installed = 0;
	}
	if (card.running) {
		say("rtl8723be: heard %u frames, %u networks, %u interrupts\n",
		    card.frames, networks, interrupts);
		rtl_stop(&card);
	}
	if (dev >= 0) {
		pci_attr_w16(dev, PCI_CR, pci_attr_r16(dev, PCI_CR) & ~PCI_CR_MAST_EN);
		(void)pci_attr_r16(dev, PCI_CR);
		dev = -1;
	}
	if (regs) {
		vm_unmap_phys(SELF, regs, BAR_SIZE);
		regs = NULL;
	}
	if (card.dma) {
		OPENSSL_cleanse(card.dma, sizeof(*card.dma));
		free_contig(card.dma, sizeof(*card.dma));
	}
	OPENSSL_cleanse(&card, sizeof(card));
	OPENSSL_cleanse(packets, sizeof(packets));
}

static int
start(unsigned instance, netdriver_addr_t *mac, uint32_t *caps, unsigned *ticks)
{
	u16_t vendor, product, command;
	u64_t base;
	u32_t size;
	phys_bytes pa;
	int i, r, io, irq;
	long join = 0;
	const char *step;

	(void)env_parse("join", "d", 0, &join, 0, 1);
	if (instance || firmware() || (join && profile())) {
		say("rtl8723be: check firmware, instance and profile\n");
		goto fail;
	}
	step = "no RTL8723BE on the PCI bus";
	pci_init();
	for (r = pci_first_dev(&i, &vendor, &product); r == 1;
	    r = pci_next_dev(&i, &vendor, &product))
		if (vendor == 0x10ec && product == 0xb723)
			break;
	if (r != 1)
		goto say_step;
	step = "the PCI service refuses the card";
	if (pci_reserve_ok(i) != OK)
		goto say_step;
	dev = i;
	/* The PCI service sets up the MSI capability on reservation. Keep
	 * bus mastering off until all descriptor addresses are valid. */
	command = pci_attr_r16(dev, PCI_CR) | PCI_CR_MEM_EN;
	pci_attr_w16(dev, PCI_CR, command & ~PCI_CR_MAST_EN);
	irq = pci_attr_r8(dev, PCI_ILR);
	step = "the card has no MSI";
	if (irq < MSI_IRQ_FIRST || irq >= NR_IRQ_VECTORS)
		goto say_step;
	step = "the card's registers are not where they should be";
	if (pci_get_bar64(dev, PCI_BAR + 8, &base, &size, &io) != OK ||
	    io || !base || size < BAR_SIZE)
		goto say_step;
	regs = vm_map_phys(SELF, (void *)(vir_bytes)base, BAR_SIZE);
	if (regs == MAP_FAILED) {
		regs = NULL;
		goto say_step;
	}
	step = "no memory for DMA below 4 GiB";
	card.dma = alloc_contig(sizeof(*card.dma), AC_ALIGN4K, &pa);
	if (!card.dma || pa > UINT32_MAX - sizeof(*card.dma) + 1)
		goto say_step;
	card.pa = pa;
	card.read = mm_read;
	card.write = mm_write;
	card.delay = delay_us;
	card.report = report;
	card.deliver = deliver;
	card.random = nonce;
	card.master = master;
	card.survey = survey;
	step = "the kernel refuses the interrupt";
	if (sys_irqsetpolicy(irq, IRQ_REENABLE, &hook) != OK)
		goto say_step;
	installed = 1;
	if (rtl_start(&card, fw, sizeof(fw))) {
		say("rtl8723be: the card stopped at %s (0x%x)\n",
		    card.step ? card.step : "the start", card.detail);
		goto fail;
	}
	if (sys_irqenable(&hook) != OK)
		goto say_step;
	memcpy(mac->na_addr, card.sta.self, 6);
	*caps = NDEV_CAP_BCAST | NDEV_CAP_MCAST;
	*ticks = (sys_hz() * 3 + 19) / 20;
	say("rtl8723be: the card is up, %s%s\n",
	    card.ssid_len ? "looking for the network" : "listening only",
	    card.uncalibrated ? " (radio not calibrated)" : "");
	if (card.uncalibrated)
		for (i = 0; i < 2; i++)
			say("rtl8723be: calibration %s: stage %u, %x %x %x\n",
			    i ? "aux" : "main", card.iqk[i].stage,
			    card.iqk[i].x, card.iqk[i].y, card.iqk[i].status);
	say("rtl8723be: antenna option %x\n", card.bt_opt);
	return OK;
say_step:
	say("rtl8723be: %s\n", step);
fail:
	stop();
	return ENXIO;
}

static ssize_t
receive(struct netdriver_data *data, size_t max)
{
	struct packet *p = &packets[head];

	if (!queued)
		return SUSPEND;
	head = (head + 1) % QUEUE;
	queued--;
	if (p->len > max)
		return 0;
	netdriver_copyout(data, 0, p->data, p->len);
	return p->len;
}

static int
send_packet(struct netdriver_data *data, size_t n)
{
	uint8_t buf[RTL_ETH];
	int r = -1;

	if (n <= sizeof(buf)) {
		netdriver_copyin(data, 0, buf, n);
		r = rtl_output(&card, buf, n);
	}
	if (r > 0)
		return SUSPEND;
	if (r < 0)
		netdriver_stat_oerror(1);
	return OK;
}

static unsigned
link_state(uint32_t *media)
{
	(void)media;
	return card.state == ONLINE ? NDEV_LINK_UP : NDEV_LINK_DOWN;
}

static void
process(int tick)
{
	rtl_poll(&card);
	if (tick)
		rtl_tick(&card);
	if (linked != (card.state == ONLINE)) {
		linked = card.state == ONLINE;
		if (!linked)
			queued = head = 0;
		netdriver_link();
	}
	netdriver_recv();
	netdriver_send();
}

static void
tick(void)
{
	process(1);
}

static void
interrupt(unsigned mask)
{
	(void)mask;
	interrupts++;
	process(0);
}

static const struct netdriver driver = {
	.ndr_name = "wlan",
	.ndr_init = start,
	.ndr_stop = stop,
	.ndr_get_link = link_state,
	.ndr_send = send_packet,
	.ndr_recv = receive,
	.ndr_tick = tick,
	.ndr_intr = interrupt
};

int
main(int argc, char **argv)
{
	env_setargs(argc, argv);
	netdriver_task(&driver);
	return 0;
}
