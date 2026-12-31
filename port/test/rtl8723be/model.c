/* SPDX-License-Identifier: BSD-2-Clause */
/* Reuse the independent AP from the WCN stand without running its main. */
#define main wcn_stand_main
#include "../wcn/wpatest.c"
#undef main
#include <assert.h>
#include "rtl.h"

static struct rtl d;
static struct rtl_dma dma;
static uint8_t regfile[8192], fw[RTL_FW_SIZE], fuse[512], llt[256];
#define BT_OPT 10 /* physical eFuse fixture offset for logical byte 0xc3 */
static unsigned written, delivered, reports, kicks, elapsed, surveys;
static int mastered, one_way, hung;	/* one_way: IQK closes only there */
static enum { GOOD, POWER, FUSE, LLT, CHECKSUM, READY, MAILBOX,
    RF_GONE, TX_FAIL, BAD_REF, RX_FAIL, UNSTABLE, RETRY, OUTLIER } fault;

static uint32_t
rd(unsigned r, unsigned w)
{
	uint32_t v = 0;
	assert(r + w <= sizeof(regfile) && !(r % w));
	memcpy(&v, regfile + r, w);
	return v;
}

/* The model owns the RF serial readback, IQK result registers and H2C
 * consumer. Save an independent image at the firmware calibration boundary. */
static uint32_t radio[256], saved_radio[256], commands[16], extensions[16];
static uint8_t saved_bb[0x1000];
static unsigned ncmd, shots, tx_runs, busy, stall, extension, last_value;
static int calibrating;

static void
put32(unsigned r, uint32_t value)
{
	memcpy(regfile + r, &value, sizeof(value));
}

static void
shot(void)
{
	unsigned setup = rd(0xe4c, 4);
	unsigned x = 0x101, y = 0x3fd;
	uint32_t status = 0;

	assert(calibrating && rd(0xe48, 4) == 0xf9000000);
	assert(rd(0x764, 4) == 0x800 && rd(0x522, 1) == 255);
	/* The way in the eFuse first, the other when that one fails. */
	assert(rd(0x948, 4) == (((fuse[BT_OPT] & 1) ^ (ncmd > 2)) ? 0x280 : 0));
	if (one_way && rd(0x948, 4) != (one_way == 1 ? 0 : 0x280)) {
		put32(0xeac, 1u << 28);
		last_value = elapsed;
		shots++;
		return;
	}
	assert((rd(0xe28, 4) >> 8) == 0x808000);
	assert(!(rd(0x100, 1) & 0xc0));
	assert(!(rd(0x40, 1) & 0x20) && rd(0x85c, 4) == 0x01c00014);
	if (shots)
		assert(elapsed - last_value >= 20000);
	last_value = elapsed;
	shots++;
	if (setup == 0x00462911) {
		tx_runs++;
		assert((radio[0xef] & 0x80000) && (radio[0xed] & 0x20));
		assert(radio[0x32] == 0xc7f87 && rd(0xe38, 4) == 0x821403ea);
		if (fault == TX_FAIL || (fault == RETRY && shots == 1))
			status = 1u << 28;
		if (fault == OUTLIER && tx_runs == 1)
			x = 0xf1;
		if (fault == UNSTABLE)
			x = 0xf1 + 10 * (tx_runs - 1);
	} else if (setup == 0x0046a911) {
		assert(radio[0x32] == 0xf7fb7);
		if (fault == BAD_REF)
			y = 15;
	} else {
		assert(setup == 0x0046a8d1 && radio[0x32] == 0xf7d77);
		assert(rd(0xe40, 4) == 0x81017ffd);
		assert(radio[0xdf] == 0xf80 && rd(0xe30, 4) == 0x38008c1c);
		if (fault == RX_FAIL)
			status = 1u << 27;
		/* Signed samples on opposite sides of zero must agree. */
		put32(0xea4, 0xfe0000);
		status |= (tx_runs == 2 ? 2u : 0x3feu) << 16;
	}
	put32(0xe94, x << 16);
	put32(0xe9c, y << 16);
	put32(0xeac, status);
}

static void
command(unsigned slot, uint32_t v)
{
	static const unsigned restore32[] = {
		0x40, 0x824, 0x85c, 0xe70, 0xeec, 0xc04, 0xc08, 0x874,
		0x948, 0xa04, 0xe28, 0xe30, 0xe40, 0xe44, 0x764
	};
	unsigned i, r;

	assert(slot == ncmd % 4 && ncmd < 16 && extension == slot + 1);
	assert(!(regfile[0x1cc] & (1u << slot)));
	extension = 0;
	commands[ncmd] = v;
	extensions[ncmd++] = rd(0x1f0 + slot * 4, 4);
	regfile[0x1cc] |= 1u << slot;
	busy = slot + 1;
	if (v == 0x16d) {
		assert(!calibrating);
		calibrating = 1;
		memcpy(saved_bb, regfile, sizeof(saved_bb));
		memcpy(saved_radio, radio, sizeof(radio));
	} else if (v == 0x6d) {
		assert(calibrating);
		calibrating = 0;
		for (i = 0; i < sizeof(restore32) / sizeof(restore32[0]); i++) {
			r = restore32[i];
			assert(!memcmp(saved_bb + r, regfile + r, 4));
		}
		assert(!memcmp(saved_bb + 0x550, regfile + 0x550, 2));
		assert(regfile[0x522] == saved_bb[0x522]);
		assert(!memcmp(saved_radio, radio, sizeof(radio)));
	} else if (v == 0x150d0067)
		last_value = elapsed;
	else if (v == 0x000c0167)
		assert(elapsed - last_value >= 200000);
}

static void
wr(unsigned r, unsigned w, uint32_t v)
{
	assert(r + w <= sizeof(regfile) && !(r % w));
	if (r >= 0x1000) {
		assert((regfile[0x80] & 1) && w == 1);
		assert((regfile[0x82] & 7) * 4096u + r - 4096 == written);
		assert(v == fw[32 + written]);
		if (++written == sizeof(fw) - 32 && fault != CHECKSUM)
			regfile[0x80] |= 4;
		return;
	}
	if (r == 0x840 && w == 4)
		radio[(v >> 20) & 255] = v & 0xfffff;
	if (r == 0x824 && (v >> 31))
		put32((rd(0x820, 4) & 0x100) ? 0x8b8 : 0x8a0,
		    fault == RF_GONE ? 0xffffffff : radio[(v >> 23) & 255]);
	if (r == 0xe48 && v == 0xf8000000)
		shot();
	if (r >= 0x1f0 && r < 0x200)
		extension = 1 + (r - 0x1f0) / 4;
	if (r >= 0x1d0 && r < 0x1e0)
		command((r - 0x1d0) / 4, v);
	if (r == 0xb4 || r == 0xbc)
		v = rd(r, w) & ~v;
	if (r == 5)
		v &= ~3;
	if (r == 0x30 && fault != FUSE) {
		assert(regfile[0xcf] == 0x69 && !(regfile[0x35] & 0x0b));
		v = 0x80000000 | fuse[(v >> 8) & 1023];
	}
	if (r == 0x1e0 && fault != LLT) {
		assert((v >> 30) == 1);
		llt[(v >> 8) & 255] = v;
		v = 0;
	}
	if (r == 0x80)
		v &= ~4;
	/* Descriptors are fetched as soon as DMA is let go. */
	if (r == 0x301 && !v)
		assert(mastered && rd(0x340, 4) == d.pa);
	if (r == 3 && !(v & 1) && (rd(3, 1) & 1))
		hung = 0;
	if (r == 0x353)
		v = (v & ~3) | hung;
	if (r == 0x664)
		v &= 0xf0000000;
	if (r == 3 && (v & 4) && (regfile[0x80] & 2) && fault != READY)
		regfile[0x80] |= 0xc0;
	if (r == 0x300) {
		assert(w == 2 && (v == 2 || v == 64));
		assert(d.transmitting && regfile[0x522] == 0);
		kicks++;
	}
	if (r == 0xe00 || r == 0xe04 || (r >= 0xe10 && r <= 0xe1c))
		assert(!v);
	if (r == 0xe08)
		assert(!(v & 0xff00));
	if (r == 0x86c)
		assert(!(v & 0xffffff00));
	if (r == 0x840 && (v >> 20) == 0x18)
		assert((v & 1023) >= 1 && (v & 1023) <= 11 &&
		    (!d.running || (v & 0xffc00) == 0x7c00));
	memcpy(regfile + r, &v, w);
}

static void
delay(unsigned us)
{
	if (busy && ncmd != stall) {
		regfile[0x1cc] &= ~(1u << (busy - 1));
		busy = 0;
	}
	elapsed += us;
	assert(elapsed < 3000000);
}

static void
report(const struct wcn_bss *b)
{
	assert(b->chan == 1 && b->ssid_len == 3);
	reports++;
}

static void
master(void)
{
	mastered = 1;
}

static void
survey(struct rtl *p)
{
	uint32_t air[16];

	rtl_air(p, air);
	assert(++surveys <= 2 && p->channel == 11 && !kicks);
	assert(rd(0x948, 4) == (p->aux ? 0x280u : 0));
}

static void
deliver(const uint8_t *eth, size_t n)
{
	assert(n == 60 && eth[12] == 8 && !memcmp(eth, STA, 6));
	delivered++;
}

static void
reset(int f)
{
	const uint8_t rom[] = {
		0x0e, 0x29, 0x81,	/* EEPROM ID */
		0xef, 0x2e, 0x20, 0x24,	/* block 23, plan and crystal */
		0x0f, 0x3d, 0, 0,	/* block 24, word 1, BT options */
		0x4f, 0x38		/* block 26, PCI MAC */
	};

	memset(&d, 0, sizeof(d));
	d.read = rd;
	d.write = wr;
	d.delay = delay;
	d.report = report;
	d.deliver = deliver;
	d.random = rnd;
	d.master = master;
	d.survey = survey;
	d.dma = &dma;
	d.pa = 0x800000;
	memset(fuse, 0xff, sizeof(fuse));
	memcpy(fuse, rom, sizeof(rom));
	memcpy(fuse + sizeof(rom), STA, 6);
	memset(regfile, 0, sizeof(regfile));
	memset(radio, 0, sizeof(radio));
	radio[0x31] = 0x13;
	radio[0x43] = 0x300bd;
	radio[0x18] = 0xfc07;	/* the synthesizer's bits, LC start */
	mastered = one_way = hung = surveys = 0;
	ncmd = shots = tx_runs = extension = busy = stall = calibrating = 0;
	fault = f;
	if (fault == MAILBOX)
		regfile[0x1cc] = 0xf;
	if (fault != POWER)
		regfile[6] = 2;
	written = elapsed = reports = delivered = kicks = 0;
}

static void
boot(void)
{
	static const uint32_t expected[] = {
		0x16d, 0x6d, 0x150d0067, 0x000c0167, 0x6e,
		0x65, 0x0860, 0x0161, 0x63
	};
	unsigned i, scale, aux = !!(fuse[BT_OPT] & 0x40);

	assert(!rtl_start(&d, fw, sizeof(fw)));
	assert(d.coex_active && ncmd == 9 && !calibrating && !busy);
	for (i = 0; i < ncmd; i++) {
		assert(commands[i] == (expected[i] | (i == 5 ? aux << 8 : 0)));
		assert(extensions[i] == (i == 3 ? 0x3c : 0));
	}
	assert(shots == (fault == RETRY ? 7u : fault == OUTLIER ? 9u : 6u));
	scale = rd(0xc80, 4) >> 22;
	assert(scale && (rd(0xc80, 4) & 1023) == (257 * scale) / 256);
	assert((rd(0xc94, 4) >> 28) == 15);
	assert(((rd(0xc80, 4) >> 16) & 63) == ((-3u * scale >> 8) & 63));
	assert((rd(0xc4c, 4) >> 31) == ((257 * scale >> 7) & 1));
	assert(((rd(0xc4c, 4) >> 29) & 1) == ((-3u * scale >> 7) & 1));
	assert((rd(0xc14, 4) & 0xffff) == (0xfe | (fault == GOOD ? 62u : 2u) << 10));
	assert(rd(0xca0, 4) >> 28 == (fault == GOOD ? 15u : 0u));
	assert(rd(0x948, 4) == (aux ? 0x280 : 0) && (regfile[0x64] & 1) == aux);
	assert((rd(0x764, 4) & 0x1800) == 0x800);	/* Wi-Fi's antenna */
	assert(rd(0x6c0, 4) == 0x55555555 && rd(0x6c4, 4) == 0x55555555);
	assert(rd(0x6c8, 4) == 0xffffff && rd(0x6cc, 4) == 3);
	assert(written == sizeof(fw) - 32 && d.running);
	assert(!memcmp(d.sta.self, STA, 6));
	assert(llt[0] == 1 && llt[244] == 255 && llt[255] == 245);
	assert(rd(0x340, 4) == d.pa && rd(0x318, 4) == d.pa +
	    offsetof(struct rtl_dma, tx[RTL_MG]));
	assert(rd(0xb0, 4) == 0x53 && rd(0xb8, 4) == 256);
	assert(rd(0x100, 2) == 0xbf && rd(0x522, 1) == 255);
	assert(rtl_send(&d, fw, 64) < 0 && !kicks);
	assert(rtl_tune(&d, 12, STA) && rtl_tune(&d, 0, STA));
	assert(d.channel == 1 && !d.transmitting);
}

static void
inject(const uint8_t *f, size_t n, uint32_t flags)
{
	unsigned i = d.rx;

	assert(dma.rx[i][0] & 0x80000000);
	assert(dma.rx[i][6] == d.pa + offsetof(struct rtl_dma, in[i]));
	if (n <= RTL_BUF - 10)
		memcpy(dma.in[i] + 10, f, n);
	dma.rx[i][0] = 0x32010000 | flags | n;
	regfile[0xb4] |= 1;
	rtl_poll(&d);
	if (!d.running)
		return;
	assert(!(regfile[0xb4] & 1) && (dma.rx[i][0] & 0x80000000));
	assert(!!(dma.rx[i][0] & 0x40000000) == (i == RTL_RX - 1));
}

static uint8_t *
take(unsigned q, uint8_t fc, size_t *n)
{
	unsigned i = (d.tx[q] + RTL_TX - 1) % RTL_TX;
	volatile uint32_t *p = dma.tx[q][i];
	uint8_t *f = dma.out[q][i];

	assert((p[0] >> 16) == 0x8c28 && p[7] == (p[0] & 65535));
	assert(p[10] == d.pa + offsetof(struct rtl_dma, out[q][i]));
	assert(p[12] == d.pa + offsetof(struct rtl_dma, tx[q][(i+1)%RTL_TX]));
	assert(p[9] == ((uint32_t)f[23] << 16 | (uint32_t)f[22] << 8));
	assert(f[0] == fc && !memcmp(f + 4, AP, 6));
	*n = p[7];
	p[0] &= 0x7fffffff;
	regfile[0xb4] |= q == RTL_BE ? 16 : 64;
	rtl_poll(&d);
	return f;
}

static void
header(uint8_t *f, uint8_t fc)
{
	memset(f, 0, 36);
	f[0] = fc;
	memcpy(f + 4, STA, 6);
	memcpy(f + 10, AP, 6);
	memcpy(f + 16, AP, 6);
}

static void
associate(struct auth *a)
{
	static const uint8_t ies[] = {0,3,'l','a','b', 1,2,0x82,0x84, 3,1,1};
	uint8_t f[256];
	size_t n;
	unsigned i, first;

	reports = 0;
	header(f, 0x80);
	f[32] = 100;
	f[34] = 1;
	memcpy(f + 36, ies, sizeof(ies));
	n = 36 + sizeof(ies);
	if (a) {
		f[34] |= 16;
		memcpy(f + n, a->ie, a->ie_len);
		n += a->ie_len;
	}
	/* Firmware reports (including BT_INFO) share the RX ring. Even a
	 * report with a valid beacon payload must never enter the MLME. */
	dma.rx[d.rx][2] = 1u << 28;
	inject(f, n, 0);
	assert(!reports && !kicks);
	inject(f, n, 0);
	assert(reports == 1 && !kicks);
	for (i = 1; i <= 11; i++) {
		assert(d.channel == i);
		rtl_tick(&d);
	}
	if (surveys == 1) {
		/* Nothing is joined before the other antenna had its round;
		 * nothing is heard on it, so the first one comes back. */
		first = !d.aux;
		assert(d.state == SCAN && !kicks);
		for (i = 1; i <= 11; i++) {
			assert(d.channel == i && d.aux == !first);
			rtl_tick(&d);
		}
		assert(surveys == 2 && d.aux == first && d.heard[first]);
	}
	if (!d.ssid_len || d.secure != !!a) {
		assert(d.state == SCAN && !kicks);
		if (!d.ssid_len) {	/* the next round: no repeat */
			assert(d.channel == 1);
			inject(f, n, 0);
			assert(reports == 1 && d.frames >= 2);
		}
		return;
	}
	assert(d.state == AUTH && kicks == 1);
	take(RTL_MG, 0xb0, &n);
	header(f, 0xb0);
	f[26] = 2;
	f[10] ^= 1;
	inject(f, 30, 0);
	assert(d.state == AUTH);
	f[10] ^= 1;
	inject(f, 30, 0);
	assert(d.state == ASSOC);
	take(RTL_MG, 0, &n);
	header(f, 0x10);
	f[28] = 1;
	f[29] = 0xc0;
	inject(f, 30, 0);
	assert(d.state == (a ? KEYS : ONLINE));
}

static void
from_ap(uint8_t *f, unsigned type)
{
	header(f, 8);
	f[1] = 2;
	memcpy(f + 24, (uint8_t[]){0xaa,0xaa,3,0,0,0}, 6);
	f[30] = type >> 8;
	f[31] = type;
}

static void
exchange(void)
{
	struct auth a = {0};
	struct kd o;
	struct rtl_key ap = {0};
	uint8_t f[1024] = {0}, eth[60] = {0}, *p;
	size_t n;
	unsigned i;

	memcpy(a.aa, AP, 6);
	memcpy(a.spa, STA, 6);
	a.ie_len = unhex(beacon_ie_hex, a.ie, sizeof(a.ie));
	a.gtk_idx = 1;
	rnd(NULL, a.pmk, 32);
	rnd(NULL, a.anonce, 32);
	rnd(NULL, a.gtk, 16);
	a.rsc[0] = 9;
	memcpy(d.pmk, a.pmk, 32);
	memcpy(d.ssid, "lab", 3);
	d.ssid_len = 3;
	d.secure = 1;
	associate(NULL);	/* no downgrade */
	associate(&a);
	memcpy(eth + 6, STA, 6);
	eth[12] = 8;
	assert(rtl_output(&d, eth, sizeof(eth)) < 0);
	from_ap(f, 0x888e);
	n = a_m1(&a, f + 32);
	inject(f, n + 32, 0);
	p = take(RTL_BE, 8, &n);
	assert(p[1] == 1 && a_m2(&a, p + 32, n - 32, d.sm.own_ie,
	    d.sm.own_ie_len));
	o = kd_m3_default(&a);
	n = a_m3(&a, f + 32, &o, I_M3);
	f[32 + T_MIC] ^= 1;
	inject(f, n + 32, 0);
	assert(d.state == KEYS && !d.pair.valid);
	f[32 + T_MIC] ^= 1;
	inject(f, n + 32, 0);
	p = take(RTL_BE, 8, &n);
	assert(p[1] == 1 && a_ack(&a, p + 32, n - 32, I_M4, a.rc));
	assert(d.state == ONLINE && d.group[1].rx[0] == 9);
	assert(!memcmp(d.group[1].tk, a.gtk, 16));
	assert(!memcmp(d.pair.tk, a.ptk + 32, 16));
	assert(!rtl_output(&d, eth, sizeof(eth)));
	p = take(RTL_BE, 8, &n);
	assert(p[1] == 0x41 && p[24] == 1 && p[22] == 0x40);
	n = a_m3(&a, f + 32, &o, I_M3);
	inject(f, 32 + n, 0);
	take(RTL_BE, 8, &n);
	assert(d.pair.tx == 1);
	ap = d.pair;
	ap.tx = 0;
	from_ap(f, 0x800);
	inject(f, 78, 0);
	assert(!delivered);
	n = rtl_encrypt(&ap, f, 78, sizeof(f));
	assert(n == 94);
	f[n-1] ^= 1;
	inject(f, n, 0);
	assert(!delivered && !d.pair.rx[0]);
	f[n-1] ^= 1;
	inject(f, n, 0);
	inject(f, n, 0);
	assert(delivered == 1 && d.pair.rx[0] == 1);
	/* A group rekey travels under the old PTK in both directions. */
	a.gtk_idx = 2;
	a.gtk[0] ^= 0xff;
	o = (struct kd){ .ngtk = 1, .gtk_len = 16 };
	from_ap(f, 0x888e);
	n = a_g1(&a, f + 32, &o) + 32;
	inject(f, n, 0);
	assert(!d.group[2].valid);
	n = rtl_encrypt(&ap, f, n, sizeof(f));
	inject(f, n, 0);
	p = take(RTL_BE, 8, &n);
	assert((p[1] & 0x40) && !d.group[1].valid && d.group[2].valid);
	n = rtl_decrypt(&ap, 0, p, n);
	assert(n > 32 && a_ack(&a, p + 32, n - 32, I_G2, a.rc));
	assert(!memcmp(a.gtk, d.group[2].tk, 16));
	for (i = 0; i < RTL_TX; i++)
		assert(!rtl_output(&d, eth, sizeof(eth)));
	assert(rtl_output(&d, eth, sizeof(eth)) == 1);
	header(f, 0xc0);
	inject(f, 26, 0);
	assert(d.state == SCAN && !d.pair.valid && !d.group[2].valid);
	assert(!d.running && !rd(0xb0, 4) && regfile[0x301] == 255);
}

static void
vectors_ccmp(void)
{
	/* Independent AESCCM vectors, Python cryptography, tag_length=8.
	 * key and payload are range(16), range(32), PN=1, priority 0/3. */
	struct rtl_key k = {.valid = 1};
	uint8_t f[128] = {8, 0x41}, expected[40];
	unsigned i;

	for (i = 0; i < 16; i++)
		k.tk[i] = i;
	for (i = 0; i < 18; i++)
		f[4+i] = i + 2;
	f[22] = 0x30;
	f[23] = 1;
	for (i = 0; i < 32; i++)
		f[24+i] = i;
	unhex("b07716f4078b956671c7294e426148b950dd6d99dbdc092fb043c083e64c8480"
	    "a37297107b2984c8", expected, 40);
	assert(rtl_encrypt(&k, f, 56, sizeof(f)) == 72);
	assert(!memcmp(expected, f + 32, 40));
	k.tx = RTL_PN_MAX;
	assert(!rtl_encrypt(&k, f, 56, sizeof(f)));
	f[0] = 0x88;
	f[1] = 0x42;
	memcpy(f + 24, (uint8_t[]){3,0,1,0,0,0x60,0,0,0,0}, 10);
	unhex("2bfe726ba4ae53bf1daaf7e9e6dd5458397ce2ccdf7bbffd0ea1cc72431549fb"
	    "51acde78ccf909dd", f + 34, 40);
	assert(!rtl_decrypt(&k, 0, f, 74));
	assert(rtl_decrypt(&k, 1, f, 74) == 58 && k.rx[3] == 1);
	for (i = 0; i < 32; i++)
		assert(f[26+i] == i);
}

int
main(int argc, char **argv)
{
	static const char *const steps[] = {
		[POWER] = "power on",
		[FUSE] = "reading the card's memory",
		[LLT] = "the packet buffer",
		[CHECKSUM] = "the firmware",
		[READY] = "the firmware",
		[MAILBOX] = "the radio's calibration"
	};
	unsigned i;

	if (argc == 2) {
		FILE *file = fopen(argv[1], "rb");
		assert(file && fread(fw, 1, sizeof(fw), file) == sizeof(fw));
		assert(fgetc(file) == EOF);
		fclose(file);
		assert(rtl_verified(fw, sizeof(fw)));
		fw[100] ^= 1;
		assert(!rtl_verified(fw, sizeof(fw)));
		fw[100] ^= 1;
	} else {
		fw[0] = 1;
		fw[1] = 0x53;
		fw[4] = 36;
		fw[12] = 0xf2;
		fw[13] = 0x7b;
		for (i = 32; i < sizeof(fw); i++)
			fw[i] = i * 13;
	}
	assert(rtl_firmware(fw, sizeof(fw)));
	assert(!rtl_firmware(fw, sizeof(fw) - 1));
	fw[1] ^= 1;
	assert(!rtl_firmware(fw, sizeof(fw)));
	fw[1] ^= 1;
	for (i = POWER; i <= MAILBOX; i++) {
		reset(i);
		assert(rtl_start(&d, fw, sizeof(fw)) && !d.running);
		assert(d.step && !strcmp(d.step, steps[i]));
		assert(!rd(0xb0, 4) && regfile[0x301] == 255);
	}
	for (i = RF_GONE; i <= UNSTABLE; i++) {
		reset(i);
		d.ssid_len = 3;	/* a station; a listener is below */
		assert(rtl_start(&d, fw, sizeof(fw)) && !d.running);
		assert(!calibrating && !d.coex_active && !kicks);
		/* Both ways are tried, unless the radio is not there. */
		assert(ncmd == (i == RF_GONE ? 3u : 5u) && commands[1] == 0x6d &&
		    commands[ncmd - 1] == 0x16e);
		assert(rd(0x764, 4) == 0x1800 && !rd(0x100, 2));
		assert(!memcmp(saved_bb + 0xc80, regfile + 0xc80, 4));
	}
	/* A listener lives with the factory defaults, and stays silent. A
	 * card whose radio does not answer at all is refused all the same. */
	reset(RF_GONE);
	assert(rtl_start(&d, fw, sizeof(fw)) && !d.running);
	for (i = TX_FAIL; i <= UNSTABLE; i++) {
		reset(i);
		assert(!rtl_start(&d, fw, sizeof(fw)) && d.running);
		assert(d.uncalibrated && !d.step && !calibrating);
		assert(!memcmp(saved_bb + 0xc80, regfile + 0xc80, 4));
		associate(NULL);
		assert(!kicks && !d.transmitting);
		rtl_stop(&d);
	}
	for (i = 1; i <= 2; i++) {
		reset(GOOD);
		one_way = i;
		fuse[BT_OPT] = i == 1;	/* the wrong one */
		hung = 3;		/* and a warm start with DMA stuck */
		regfile[3] |= 1;
		assert(!rtl_start(&d, fw, sizeof(fw)) && !d.uncalibrated);
		assert(ncmd == 11 && shots == 12 && !hung);
		assert(d.iqk[i == 1].status >> 28 && !(d.iqk[i != 1].status >> 28));
		rtl_stop(&d);
	}
	/* The better antenna wins, whichever the eFuse names. */
	for (i = 0; i <= 1; i++) {
		unsigned c;

		reset(GOOD);
		fuse[BT_OPT] = i ? 0x40 : 0;
		boot();
		assert(d.aux == i);
		for (c = 0; c < 11; c++)
			rtl_tick(&d);
		assert(d.aux == !i && surveys == 1);
		inject(fw, 128, 0);
		for (c = 0; c < 11; c++)
			rtl_tick(&d);
		assert(surveys == 2 && d.aux == !i && d.heard[!i] == 1);
		rtl_stop(&d);
	}
	/* Both hear, the first one more: it is the one to stay with. */
	reset(GOOD);
	boot();
	for (i = 0; i < 25; i++) {
		if (i == 0 || i == 1 || i == 12)
			inject(fw, 128, 0);
		rtl_tick(&d);
	}
	assert(surveys == 2 && d.aux == 0 && d.heard[0] == 2 && d.heard[1] == 1);
	rtl_stop(&d);
	for (i = 1; i <= 9; i++) {
		reset(GOOD);
		stall = i;
		assert(rtl_start(&d, fw, sizeof(fw)) && !d.running);
		assert(!calibrating && !d.coex_active && !kicks && rd(0x764, 4) == 0x1800);
	}
	for (i = RETRY; i <= OUTLIER; i++) {
		reset(i);
		fuse[BT_OPT] = i == RETRY ? 0x41 : 0x40;
		boot();
		if (i == RETRY)
			stall = 10; /* the firmware never consumes BT_GRANT */
		rtl_stop(&d);
		assert(rd(0x764, 4) == 0x1800 && !rd(0x100, 2));
		assert(commands[9] == 0x16e && !d.coex_active);
	}
	reset(GOOD);
	fuse[BT_OPT] = 0xff;
	assert(rtl_start(&d, fw, sizeof(fw)) && !written && !shots && !ncmd);
	assert(!strcmp(d.step, "the antenna option in the card's memory"));
	reset(GOOD);
	fuse[4] = 0xff;
	assert(rtl_start(&d, fw, sizeof(fw)) && !written);
	assert(!strcmp(d.step, "the antenna option in the card's memory"));
	reset(GOOD);
	fuse[5] = 0x7f;	/* a plan nobody has written down */
	assert(rtl_start(&d, fw, sizeof(fw)) && !written);
	assert(!strcmp(d.step, "the card's channel plan") && d.detail == 0x7f);
	reset(GOOD);
	d.pa = 0xfffff000;
	assert(rtl_start(&d, fw, sizeof(fw)) && !written);
	reset(GOOD);
	boot();
	associate(NULL);
	memcpy(d.ssid, "lab", 3);
	d.ssid_len = 3;
	rtl_leave(&d);	/* a station starts with an empty table */
	associate(NULL);
	for (i = 0; i < 26; i++)
		rtl_tick(&d);
	assert(d.state == SCAN);
	rtl_stop(&d);
	reset(GOOD);
	boot();
	for (i = 0; i < RTL_RX + 1; i++)
		inject(fw, 2047, 0);
	inject(fw, 128, 0x4000);
	assert(!reports && !kicks);
	exchange();
	rtl_stop(&d);
	vectors_ccmp();
	puts("RTL8723BE model: boot, IQK, Bluetooth PTA, faults, DMA, passive scan, STA, WPA2 and CCMP passed");
	return 0;
}
