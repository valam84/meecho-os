/* SPDX-License-Identifier: BSD-2-Clause */
/* RTL8723BE PCIe. Register sequences and programming data from FreeBSD
 * rtwn (see NOTICE). Only BAR2 is mapped. The model uses the same code. */
#include <string.h>
#include <openssl/crypto.h>
#include <openssl/sha.h>
#include "rtl.h"
#include "io.h"
#include "tables.h"

#define OWN 0x80000000u
#define END 0x40000000u
#define HIMR 0xb0
#define HISR 0xb4
#define HIMRE 0xb8
#define HISRE 0xbc
#define IRQ_MASK 0x53	/* RX, RX descriptor unavailable, BE and MG complete */
#define IRQ_EXT 0x100	/* RX FIFO overflow */
#define FWDL 0x80
#define PCIE 0x300
#define PAUSE 0x522
#define CR 0x100
#define APS 0x004
#define LLT 0x1e0
#define EFUSE 0x30
_Static_assert(COUNT(rtl8723b_bb_regs) == COUNT(rtl8723b_bb_vals), "BB");
_Static_assert(COUNT(rtl8723b_rf_regs) == COUNT(rtl8723b_rf_vals), "RF");

static int
wait_bits(struct rtl *d, unsigned reg, uint32_t mask, uint32_t value,
    unsigned tries, unsigned us)
{
	while (tries--) {
		uint32_t v = R32(reg);
		if (v == UINT32_MAX)
			return -1;
		if ((v & mask) == value)
			return 0;
		d->delay(us);
	}
	return -1;
}

/* A warm start may find the card's PCIe DMA engine hung (0x350 bits 25:24),
 * and then no descriptor ever moves. From r23be_reset_pcie_interface_dma. */
static void
unhang(struct rtl *d)
{
	unsigned cr = R8(CR);

	if (!(R8(0x353) & 4)) {
		UPDATE8(0x353, 0, 4);
		d->delay(100000);
	}
	if (!(R8(0x353) & 3))
		return;
	UPDATE8(0x1c, 3, 0);
	UPDATE8(0xcc, 0, 4);
	UPDATE8(0x286, 0, 4);
	W8(PCIE + 1, 0xff);
	if (cr && cr != 0xea)
		W8(CR, 0);
	UPDATE8(3, 1, 0);
	UPDATE8(3, 0, 1);
	UPDATE8(0xfa, 0, 2);
	UPDATE8(0xcc, 4, 0);
}

static int
power(struct rtl *d)
{
	unhang(d);
	W8(0x1c, 0);
	UPDATE8(APS + 1, 0x9c, 0);
	UPDATE8(0x75, 0, 1);
	if (wait_bits(d, APS, 0x20000, 0x20000, 5000, 10))
		return -1;
	UPDATE8(0x75, 1, 0);
	UPDATE8(APS + 2, 0, 1);
	UPDATE8(APS + 1, 0x98, 1);
	if (wait_bits(d, APS, 0x100, 0, 5000, 10))
		return -1;
	UPDATE8(0x10, 0, 0x40);
	UPDATE8(0x49, 0, 2);
	UPDATE8(0x63, 0, 2);
	UPDATE8(0x62, 2, 0);
	UPDATE8(0x69, 0, 0x40);
	UPDATE8(0x68, 0, 8);
	UPDATE8(APS, 0, 0x10);
	W8(PCIE + 1, 0xff);
	W8(PAUSE, 0xff);
	W16(CR, 0x3f);	/* Keep MAC TX/RX and hardware crypto off. */
	d->delay(2000);
	if (R8(0xf3) & 1)
		UPDATE8(0x7c, 0, 0x40);
	UPDATE8(8, 0, 8);
	UPDATE8(0x41, 0x10, 0);
	UPDATE8(PCIE + 3, 0, 0x77);
	W32(0x304, 0);
	W32(0x1c0, 0);
	W8(0x577, 3);
	W32(0x58, 0);
	UPDATE8(0xf0, 0x80, 0);
	return 0;
}

static int
fuse_byte(struct rtl *d, unsigned *pos, uint8_t *out)
{
	if (*pos >= 512)
		return -1;
	UPDATE32(EFUSE, 0x8003ff00u, (*pos)++ << 8);
	if (wait_bits(d, EFUSE, OWN, OWN, 100, 10))
		return -1;
	*out = R8(EFUSE);
	return 0;
}

static int
read_rom(struct rtl *d, uint8_t rom[512])
{
	unsigned pos = 0, block, i, p;
	uint8_t hdr;
	int result = -1;

	memset(rom, 0xff, 512);
	W8(0xcf, 0x69);
	UPDATE8(3, 0, 0x10);
	UPDATE8(8, 0, 0x22);
	UPDATE8(0x35, 0x0b, 0);	/* Wi-Fi bank, programming disabled. */
	while (!fuse_byte(d, &pos, &hdr)) {
		if (hdr == 0xff) {
			result = 0;
			break;
		}
		block = hdr >> 4;
		if ((hdr & 31) == 15) {
			block = hdr >> 5;
			if (fuse_byte(d, &pos, &hdr))
				break;
			if ((hdr & 15) == 15)
				continue;
			block |= (hdr & 0xf0) >> 1;
		}
		if (block >= 64)
			break;
		for (i = 0; i < 4; i++) {
			if (hdr & (1u << i))
				continue;
			p = block * 8 + 2 * i;
			if (fuse_byte(d, &pos, rom + p) ||
			    fuse_byte(d, &pos, rom + p + 1))
				goto out;
		}
	}
out:
	W8(0xcf, 0);
	d->detail = rom[0] | rom[1] << 8;
	if (result || d->detail != 0x8129)
		return -1;
	/* An erased BT option byte cannot identify the antenna wiring. */
	d->step = "the antenna option in the card's memory";
	d->detail = rom[0xc3];
	if (rom[0xc3] == 0xff)
		return -1;
	d->step = "the address in the card's memory";
	d->detail = 0;
	if ((rom[0xd0] & 1) || !memcmp(rom + 0xd0, (uint8_t[6]){0}, 6))
		return -1;
	/* No default country, no expansion of the factory plan. Only the
	 * common 1..11 subset, even for boards with more channels. */
	d->step = "the card's channel plan";
	d->detail = rom[0xb8];
	switch (rom[0xb8] & 0x7f) {
	case 0x00: case 0x20: case 0x21: case 0x22: case 0x26:
		break;
	default:
		return -1;
	}
	memcpy(d->sta.self, rom + 0xd0, 6);
	return 0;
}

static unsigned
le16(const uint8_t *p)
{
	return p[0] | p[1] << 8;
}

int
rtl_firmware(const uint8_t *fw, size_t n)
{
	return fw && n == RTL_FW_SIZE && (le16(fw) >> 4) == 0x530 &&
	    le16(fw + 4) == 36 && le16(fw + 12) == n - 32;
}

/* Pin the complete unmodified image before accessing PCI. */
int
rtl_verified(const uint8_t *fw, size_t n)
{
	static const uint8_t digest[32] = {
		0xad,0xba,0x42,0xad,0xe5,0x55,0xa5,0xe4,
		0x38,0x33,0x73,0xb7,0x67,0x06,0x44,0x3f,
		0x27,0xbf,0x0f,0x00,0x6f,0xbc,0x29,0x6a,
		0x64,0x0c,0x71,0x55,0x19,0x2f,0xeb,0xf2
	};
	uint8_t hash[32];

	return rtl_firmware(fw, n) && SHA256(fw, n, hash) &&
	    !memcmp(hash, digest, sizeof(hash));
}

static int
download(struct rtl *d, const uint8_t *p, size_t n)
{
	unsigned i;

	if (R8(FWDL) & 0x80) {
		W8(FWDL, 0);
		UPDATE8(3, 4, 0);
	}
	UPDATE8(3, 0, 4);
	UPDATE8(FWDL, 0, 1);
	if (wait_bits(d, FWDL, 1, 1, 100, 1000))
		return -1;
	UPDATE8(FWDL + 2, 8, 0);
	UPDATE8(FWDL, 0, 4);	/* W1C checksum report */
	for (i = 0; i < n; i++) {
		if (!(i & 4095))
			UPDATE8(FWDL + 2, 7, i >> 12);
		W8(0x1000 + (i & 4095), p[i]);
	}
	if (wait_bits(d, FWDL, 4, 4, 25, 10000))
		return -1;
	UPDATE8(FWDL, 0x41, 2);
	UPDATE8(0x1d, 1, 0);
	UPDATE8(3, 4, 0);
	UPDATE8(0x1d, 0, 1);
	UPDATE8(3, 0, 4);
	return wait_bits(d, FWDL, 0x40, 0x40, 20, 10000);
}

static int
pages(struct rtl *d)
{
	unsigned i, next;

	/* Pages 0..244 terminate, 245..255 form the beacon ring. */
	for (i = 0; i < 256; i++) {
		next = i == 244 ? 255 : i == 255 ? 245 : i + 1;
		W32(LLT, 0x40000000 | i << 8 | next);
		if (wait_bits(d, LLT, 0xc0000000, 0, 20, 10))
			return -1;
	}
	W8(0x214, 0);
	W32(0x200, 0x80e40808);	/* public 228, low 8, high 8 */
	W8(0x424, 245);
	W8(0x425, 245);
	W8(0x45d, 245);
	W8(0x114, 245);
	W8(0x209, 245);
	W16(0x10c, 0xf5b1);
	W16(0x116, 0x27ff);
	W8(0x104, 0x31);
	return 0;
}

/* RF 0xb2 and 0xb6 may refuse a write when hot. 0xb2 takes the next one only
 * after the channel register was touched. From r23b_rf_write. */
static void
rf_program(struct rtl *d, unsigned r, uint32_t v)
{
	uint32_t mask = r == 0xb2 ? 0xfffff : 0xfff00;
	unsigned i;

	rtl_rf_write(d, r, v);
	if (r != 0xb2 && r != 0xb6)
		return;
	for (i = 0; i < 6 && ((rtl_rf_read(d, r) ^ v) & mask); i++) {
		rtl_rf_write(d, r, v);
		if (r == 0xb2)
			rtl_rf_write(d, 0x18, 0x0fc07);
	}
}

static int
radio(struct rtl *d, const uint8_t *rom)
{
	unsigned i, r, v, cap = rom[0xb9] == 255 ? 32 : rom[0xb9] & 63;
	int aux = !!(rom[0xc3] & 0x40);

	UPDATE8(3, 0, 0x20);
	W8(2, 0xe3);
	UPDATE8(0x4e, 0, 0x80);
	W32(0x948, aux ? 0 : 0x280);
	W8(0x1f, 7);
	d->delay(10);
	rtl_rf_write(d, 1, 0x780);
	W8(0x25, 0x80);
	for (i = 0; i < COUNT(rtl8723b_bb_regs); i++) {
		r = rtl8723b_bb_regs[i];
		v = rtl8723b_bb_vals[i];
		/* Do not load generic TX gain indices from the BB table.
		 * Use hardware minimum on path A for all rates, including ACK. */
		if (r == 0xe00 || r == 0xe04 || (r >= 0xe10 && r <= 0xe1c))
			v = 0;
		if (r == 0xe08)
			v &= ~0xff00u;
		if (r == 0x86c)
			v &= 255;
		W32(r, v);
		d->delay(1);
	}
	for (i = 0; i < COUNT(rtl8723b_agc_vals); i++) {
		W32(0xc78, rtl8723b_agc_vals[i]);
		d->delay(1);
	}
	W32(0xc50, 0x69553422);
	d->delay(1);
	W32(0xc50, 0x69553420);
	W32(0x824, 0x00390204);
	UPDATE32(0x2c, 0xfff000, (cap | cap << 6) << 12);
	UPDATE32(0x860, 0, 0x100010);
	UPDATE32(0x824, 0xc00, 0);
	for (i = 0; i < COUNT(rtl8723b_rf_regs); i++) {
		r = rtl8723b_rf_regs[i];
		v = rtl8723b_rf_vals[i];
		if (r > 0xf8)
			d->delay(v ? v : 50000);
		else
			rf_program(d, r, v);
	}
	/* The upper bits are the synthesizer's own and stay on every
	 * channel. An absent radio is refused by the calibration. */
	d->rf_chan = rtl_rf_read(d, 0x18);
	d->rf_chan = d->rf_chan == 0xfffff ? 0 : d->rf_chan & ~0x8fffu;
	UPDATE32(0x800, 1, 0x03000000);
	UPDATE32(0x900, 1, 0);
	UPDATE32(0xce4, 0xc0000000, 0);
	W16(0x668, d->read(0x668, 2) & ~0x180);
	W8(0x483, 0);
	rtl_rf_write(d, 0xb0, 0xdfbe0);
	rtl_rf_write(d, 0x18, 0x8c01);	/* LC calibration, 20 MHz, channel 1 */
	d->delay(200000);
	rtl_rf_write(d, 0xb0, 0xdffe0);
	if (rtl_radio_setup(d, rom[0xc3]))
		return -1;
	UPDATE8(0x421, 0, 0x10);
	return 0;
}

#define DMA(member) (d->pa + offsetof(struct rtl_dma, member))

static void
rearm(struct rtl *d, unsigned i)
{
	volatile uint32_t *p = d->dma->rx[i];

	p[1] = p[2] = p[3] = p[4] = p[5] = 0;
	p[6] = DMA(in[i]);
	p[7] = 0;
	__atomic_store_n(p, OWN | RTL_BUF | (i == RTL_RX - 1 ? END : 0),
	    __ATOMIC_RELEASE);
}

static void
rings(struct rtl *d)
{
	unsigned q, i;

	memset(d->dma, 0, sizeof(*d->dma));
	d->rx = 0;
	for (i = 0; i < RTL_RX; i++)
		rearm(d, i);
	for (q = 0; q < 2; q++) {
		d->tx[q] = 0;
		for (i = 0; i < RTL_TX; i++) {
			d->dma->tx[q][i][10] = DMA(out[q][i]);
			d->dma->tx[q][i][12] = DMA(tx[q][(i + 1) % RTL_TX]);
		}
	}
	W32(0x330, DMA(tx[RTL_BE]));
	W32(0x318, DMA(tx[RTL_MG]));
	W32(0x340, DMA(rx));
}

/* An old descriptor must never become eligible for transmission on
 * another channel or after another association. Fail closed on a hang. */
static int
drain(struct rtl *d)
{
	unsigned i, q, tries;
	uint32_t busy;

	for (tries = 0; tries < 500; tries++) {
		busy = 0;
		for (q = 0; q < 2; q++)
			for (i = 0; i < RTL_TX; i++)
				busy |= __atomic_load_n(&d->dma->tx[q][i][0],
				    __ATOMIC_ACQUIRE) & OWN;
		if (!busy && !R32(0x5f8))
			return 0;
		d->delay(100);
	}
	return -1;
}

int
rtl_tune(struct rtl *d, unsigned chan, const uint8_t *ap)
{
	unsigned i;

	if (!d->running || !chan || chan > RTL_LAST_CHAN)
		return -1;
	if (d->transmitting && drain(d)) {
		rtl_stop(d);
		return -1;
	}
	d->transmitting = 0;
	W8(PAUSE, 0xff);
	W8(CR, 0x3f);
	UPDATE8(0x102, 3, 0);
	rtl_rf_write(d, 0x18, d->rf_chan | 0xc00 | chan);
	d->delay(10000);
	d->channel = chan;
	W16(0x6a4, ap ? 0xffff : 0);
	if (ap) {
		for (i = 0; i < 6; i++)
			W8(0x618 + i, ap[i]);
		UPDATE8(0x102, 3, 2);
		W16(0x440, 1u << d->rate);
		W8(CR, 0xff);
		W8(PAUSE, 0);
		d->transmitting = 1;
	} else
		W8(CR, 0xbf);	/* passive scan: RX only */
	return 0;
}

int
rtl_send(struct rtl *d, const uint8_t *f, size_t n)
{
	unsigned q, i, seq;
	volatile uint32_t *p;

	if (!d->running || !d->transmitting || n < 24 || n > RTL_BUF)
		return -1;
	q = f[0] == WCN_FC_DATA ? RTL_BE : RTL_MG;
	i = d->tx[q];
	p = d->dma->tx[q][i];
	if (__atomic_load_n(p, __ATOMIC_ACQUIRE) & OWN)
		return 1;
	memcpy(d->dma->out[q][i], f, n);
	seq = le16(f + 22) >> 4;
	/* RAID 11b/11g and QSEL, no hardware cipher. */
	p[1] = (d->rate == 0 ? 8u : 7u) << 16 | (q == RTL_MG ? 0x1200 : 0);
	p[2] = 0;
	p[3] = 0x500;	/* driver rate, no fallback */
	p[4] = d->rate | 0x20000 | (7 << 18);
	p[5] = p[6] = 0;
	p[7] = n;
	p[8] = 0;
	p[9] = seq << 12;
	__atomic_store_n(p, OWN | 0x0c280000 | n, __ATOMIC_RELEASE);
	d->tx[q] = (i + 1) % RTL_TX;
	W16(PCIE, q == RTL_MG ? 1 << 6 : 1 << 1);
	return 0;
}

static int
signal_dbm(const uint8_t *phy, unsigned rate)
{
	static const int gain[8] = {16, 6, -50, -50, -14, -50, -34, -50};

	if (rate >= 4)
		return (phy[4] >> 1) - 110;
	return gain[phy[5] >> 5] - 2 * (phy[5] & 31);
}

/* The MAC's own count of what came from the air, by kind, and a new start:
 * it tells a deaf radio from a receive ring that nothing reaches. */
void
rtl_air(struct rtl *d, uint32_t count[16])
{
	unsigned i;

	for (i = 0; i < 16; i++) {
		W32(0x664, i << 28);
		count[i] = R32(0x664) & 0xfffff;
		W32(0x664, i << 28 | 1u << 27);
	}
	W32(0x664, 0);
}

void
rtl_poll(struct rtl *d)
{
	unsigned i, count, n, off;
	uint32_t stat, ext, flags;
	volatile uint32_t *p;
	uint8_t *buf;
	int rssi;

	if (!d->running)
		return;
	stat = R32(HISR);
	ext = R32(HISRE);
	if (stat == UINT32_MAX || ext == UINT32_MAX) {
		rtl_stop(d);
		return;
	}
	d->events |= stat;
	W32(HIMR, 0);
	W32(HIMRE, 0);
	W32(HISR, stat & IRQ_MASK);
	W32(HISRE, ext & IRQ_EXT);
	for (count = 0; count < RTL_RX; count++) {
		i = d->rx;
		p = d->dma->rx[i];
		flags = __atomic_load_n(p, __ATOMIC_ACQUIRE);
		if (flags & OWN)
			break;
		n = flags & 0x3fff;
		off = ((flags >> 16) & 15) * 8 + ((flags >> 24) & 3);
		buf = d->dma->in[i];
		d->filled++;
		if (p[2] & 0x10000000)
			d->reports++;
		/* Whole MPDU (first and last segment, or neither mark),
		 * no CRC/ICV error, no C2H report. */
		if (!(flags & 0xc000) && (flags >> 28 & 3) % 3 == 0 &&
		    !(p[2] & 0x10000000) && n + off <= RTL_BUF) {
			rssi = off >= 8 && (flags & 0x04000000) ?
			    signal_dbm(buf, p[3] & 0x7f) : -110;
			d->frames++;
			rtl_input(d, buf + off, n, rssi);
		}
		if (!d->running)
			return;
		rearm(d, i);
		d->rx = (i + 1) % RTL_RX;
	}
	W32(HIMRE, IRQ_EXT);
	W32(HIMR, IRQ_MASK);
}

int
rtl_start(struct rtl *d, const uint8_t *fw, size_t n)
{
	uint8_t rom[512];
	unsigned i;

	if (!rtl_firmware(fw, n) || !d->dma || !d->pa || (d->pa & 4095) ||
	    sizeof(*d->dma) - 1 > UINT32_MAX - d->pa)
		return -1;
	W32(HIMR, 0);
	W32(HIMRE, 0);
	d->detail = 0;
	d->uncalibrated = 0;
	d->frames = d->filled = d->reports = d->mark = d->tried = 0;
	d->events = 0;
	d->heard[0] = d->heard[1] = 0;
	memset(d->iqk, 0, sizeof(d->iqk));
	d->step = "power on";
	if (power(d))
		goto fail;
	d->step = "reading the card's memory";
	if (read_rom(d, rom))
		goto fail;
	d->step = "the firmware";
	d->detail = 0;
	if (download(d, fw + 32, n - 32)) {
		d->detail = R32(FWDL);
		goto fail;
	}
	for (i = 0; i < COUNT(rtl8723b_mac); i++)
		W8(rtl8723b_mac[i].reg, rtl8723b_mac[i].val);
	d->step = "the packet buffer";
	if (pages(d))
		goto fail;
	rings(d);
	W8(0x423, 0);	/* software numbers every MPDU */
	W16(0x680, 0);
	W16(0x428, 0x100a);
	W16(0x63a, 0x100a);
	W16(0x514, 0x100a);
	W16(0x516, 0x100a);
	W32(0x604, 0x03008200);
	W32(0x608, 0x1000280e);	/* PHY info, data/mgmt, no appended FCS */
	W8(0x60f, 4);
	W16(0x6a0, 0xffff);
	W16(0x6a2, 0);
	for (i = 0; i < 6; i++)
		W8(0x610 + i, d->sta.self[i]);
	d->step = "the radio";
	if (radio(d, rom))
		goto fail;
	d->step = NULL;
	d->running = 1;
	rtl_leave(d);
	/* The first thing the card does now is to fetch a descriptor. */
	d->master();
	UPDATE8(0x286, 4, 0);
	W8(PCIE + 1, 0);
	W32(HISR, UINT32_MAX);
	W32(HISRE, UINT32_MAX);
	W32(HIMRE, IRQ_EXT);
	W32(HIMR, IRQ_MASK);
	return 0;
fail:
	rtl_stop(d);
	return -1;
}

void
rtl_stop(struct rtl *d)
{
	d->running = d->transmitting = 0;
	W32(HIMR, 0);
	W32(HIMRE, 0);
	W8(PAUSE, 0xff);
	W8(PCIE + 1, 0xff);
	UPDATE8(0x286, 0, 4);
	rtl_radio_release(d);
	W16(CR, 0);
	UPDATE8(2, 3, 0);
	UPDATE8(3, 4, 0);
	W8(FWDL, 0);
	W8(0x1f, 0);
	UPDATE8(APS + 1, 0, 2);
	(void)wait_bits(d, APS, 0x200, 0, 5000, 10);
	rtl_leave(d);
	OPENSSL_cleanse(d->pmk, sizeof(d->pmk));
}
