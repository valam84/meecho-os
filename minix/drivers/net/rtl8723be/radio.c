/*
 * Copyright (c) 2026 Ahmad Khalifa <vexeduxr@FreeBSD.org>
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * RTL8723B path A IQK and Bluetooth coexistence. Adapted from FreeBSD
 * rtwn rtl8723b/r23b_{calib,init}.c. See NOTICE for the other sources.
 */
#include "io.h"

#define ANT_SEL 0x948
#define GNT_BT  0x764
#define IQK     0xe28
#define TX_IQK  0xe40
#define RX_IQK  0xe44
#define TX_X    0xe94
#define TX_Y    0xe9c
#define RX_X    0xea4
#define RX_Y    0xeac
#define HSSI    0x824

enum command {
	PS_TDMA = 0x60, BT_INFO = 0x61, BT_WLANACT = 0x63, ANT_INV = 0x65,
	BT_MP_OPER = 0x67, WLAN_CALIB = 0x6d, BT_GRANT = 0x6e
};

static int
wait_mailbox(struct rtl *d, unsigned slot)
{
	unsigned tries;

	for (tries = 0; tries < 100; tries++) {
		if (!(R8(0x1cc) & (1u << slot)))
			return 0;
		d->delay(2000);
	}
	return -1;
}

/* Firmware consumes four rotating mailboxes. Write the extension first.
 * Wait for consumption before changing an RF path or stopping the MCU. */
static int
h2c(struct rtl *d, enum command id, uint8_t a, uint8_t b, uint8_t c, uint8_t e)
{
	unsigned slot = d->h2c_slot;

	if (wait_mailbox(d, slot))
		return -1;
	W32(0x1f0 + 4 * slot, e);
	W32(0x1d0 + 4 * slot, id | a << 8 | b << 16 | (uint32_t)c << 24);
	d->h2c_slot = (slot + 1) % 4;
	return wait_mailbox(d, slot);
}

uint32_t
rtl_rf_read(struct rtl *d, unsigned addr)
{
	uint32_t hssi = R32(HSSI) & 0x007fffff;

	W32(HSSI, hssi | addr << 23);
	d->delay(10);
	UPDATE32(HSSI, 0x80000000, 0);
	d->delay(100);
	UPDATE32(HSSI, 0, 0x80000000);
	d->delay(20);
	return R32((R32(0x820) & 0x100) ? 0x8b8 : 0x8a0) & 0xfffff;
}

/* Save complete words, including the other GPIO mux fields. Never touch
 * TXAGC. RF path A uses a different PA setup during internal loopback. */
static const uint16_t adda[] = {
	0x85c, 0xe6c, 0xe70, 0xe74, 0xe78, 0xe7c, 0xe80, 0xe84,
	0xe88, 0xe8c, 0xed0, 0xed4, 0xed8, 0xedc, 0xee0, 0xeec
};
static const uint16_t baseband[] = {
	0xc04, 0xc08, 0x874, 0xb68, 0xb6c, 0x870, 0x860, 0x864, 0xa04,
	0x040, IQK, 0xe30, 0xe34, 0xe38, 0xe3c, TX_IQK, RX_IQK,
	0xe4c, 0xe50, 0xe54, 0xe58, 0xe5c
};
enum { RF_SWITCH = 6, RF_LUT };
static const uint8_t radio_regs[] = {
	0x30, 0x31, 0x32, 0xdf, 0x55, 0x43,
	[RF_SWITCH] = 0xed, [RF_LUT] = 0xef
};

struct snapshot {
	uint32_t ad[COUNT(adda)], bb[COUNT(baseband)], rf[COUNT(radio_regs)];
	uint32_t grant, antenna, hssi;
	uint8_t pause, bcn[2];
};

static int
save(struct rtl *d, struct snapshot *s)
{
	unsigned i;

	s->pause = R8(0x522);
	s->bcn[0] = R8(0x550);
	s->bcn[1] = R8(0x551);
	s->antenna = R32(ANT_SEL);
	s->grant = R32(GNT_BT);
	s->hssi = R32(HSSI);
	for (i = 0; i < COUNT(adda); i++)
		s->ad[i] = R32(adda[i]);
	for (i = 0; i < COUNT(baseband); i++)
		s->bb[i] = R32(baseband[i]);
	for (i = 0; i < COUNT(radio_regs); i++) {
		s->rf[i] = rtl_rf_read(d, radio_regs[i]);
		if (s->rf[i] == 0xfffff) {
			/* Never replay absent-device readback into PA registers. */
			W32(HSSI, s->hssi);
			return -1;
		}
	}
	return 0;
}

static void
restore(struct rtl *d, const struct snapshot *s)
{
	unsigned i;

	UPDATE32(IQK, 0xffffff00, 0);
	/* Restore the LUT and switch write enables last. */
	for (i = 0; i < COUNT(radio_regs); i++)
		rtl_rf_write(d, radio_regs[i], s->rf[i]);
	for (i = 0; i < COUNT(adda); i++)
		W32(adda[i], s->ad[i]);
	for (i = 0; i < COUNT(baseband); i++)
		W32(baseband[i], s->bb[i]);
	W32(HSSI, s->hssi);
	W32(ANT_SEL, s->antenna);
	W32(GNT_BT, s->grant);
	W8(0x550, s->bcn[0]);
	W8(0x551, s->bcn[1]);
	W8(0x522, s->pause);
}

enum stage { TX, RX_REFERENCE, RX };

struct iq {
	int x, y;
};

struct sample {
	struct iq tx, rx;
};

static int
measure(struct rtl *d, enum stage stage, unsigned path, struct iq *out)
{
	static const struct {
		uint32_t pa, tx_pi, rx_pi, agc;
	} setup[] = {
		[TX] = {0xc7f87, 0x821403ea, 0x28110000, 0x00462911},
		[RX_REFERENCE] = {0xf7fb7, 0x82160ff0, 0x28110000, 0x0046a911},
		[RX] = {0xf7d77, 0x82110000, 0x2816001f, 0x0046a8d1}
	};
	uint32_t antenna = R32(ANT_SEL), status, x, y;
	int rx = stage == RX;
	struct rtl_iqk *seen = &d->iqk[path != 0];

	rtl_rf_write(d, 0x30, stage == TX ? 0x20000 : 0x30000);
	rtl_rf_write(d, 0x31, stage == TX ? 0x3f : 0x1f);
	rtl_rf_write(d, 0x32, setup[stage].pa);
	if (rx) {
		rtl_rf_write(d, 0xdf, 0xf80);
		rtl_rf_write(d, 0x55, 0x4021f);
	} else
		W32(TX_IQK, 0x01007c00);
	W32(RX_IQK, 0x01004800);
	W32(0xe30, rx ? 0x38008c1c : 0x18008c1c);
	W32(0xe34, rx ? 0x18008c1c : 0x38008c1c);
	W32(0xe50, 0x38008c1c);
	W32(0xe54, 0x38008c1c);
	W32(0xe38, setup[stage].tx_pi);
	W32(0xe3c, setup[stage].rx_pi);
	W32(0xe58, 0x82110000);
	W32(0xe5c, 0x28110000);
	W32(0xe4c, setup[stage].agc);

	UPDATE32(IQK, 0xffffff00, 0x80800000);
	W32(ANT_SEL, path);
	W32(GNT_BT, 0x800);
	W32(0xe48, 0xf9000000);
	W32(0xe48, 0xf8000000);
	d->delay(20000);
	W32(ANT_SEL, antenna);
	W32(GNT_BT, 0x1800);
	UPDATE32(IQK, 0xffffff00, 0);
	if (rx)
		rtl_rf_write(d, 0xdf, 0x780);

	/* Test failure flags on the original status, before extracting Y. */
	status = R32(RX_Y);
	x = R32(rx ? RX_X : TX_X);
	y = rx ? status : R32(TX_Y);
	seen->stage = stage;
	seen->x = x;
	seen->y = y;
	seen->status = status;
	if (status & (rx ? 1u << 27 : 1u << 28))
		return -1;
	out->x = (x >> 16) & 1023;
	out->y = (y >> 16) & 1023;
	if (out->y >= 512)
		out->y -= 1024;
	return out->x > 0xf0 && out->x < 0x110 &&
	    out->y > -15 && out->y < 15 ? 0 : -1;
}

static int
trial(struct rtl *d, unsigned path, struct sample *s)
{
	struct iq ref;
	unsigned i;

	for (i = 0; i < 2; i++)
		if (!measure(d, TX, path, &s->tx))
			break;
	if (i == 2)
		return -1;

	for (i = 0; i < 2; i++) {
		if (measure(d, RX_REFERENCE, path, &ref))
			continue;
		W32(TX_IQK, 0x80007c00u | ref.x << 16 | (ref.y & 1023));
		if (!measure(d, RX, path, &s->rx))
			return 0;
	}
	return -1;
}

static int
consistent(struct iq a, struct iq b)
{
	int dx = a.x - b.x, dy = a.y - b.y;

	return dx >= -5 && dx <= 5 && dy >= -5 && dy <= 5;
}

/* Layout of the path A correction matrix shared with rtl8188e. Preserve
 * the board's scale in bits 31:22. Products are signed fixed point. */
static void
apply(struct rtl *d, const struct sample *s)
{
	int scale = R32(0xc80) >> 22;
	uint32_t x = s->tx.x * scale, y = s->tx.y * scale;
	uint32_t rx_y = s->rx.y & 1023;

	UPDATE32(0xc80, 0x003f03ff, ((x >> 8) & 1023) | ((y & 0x3f00) << 8));
	UPDATE32(0xc94, 0xf0000000, (y & 0x3c000) << 14);
	UPDATE32(0xc4c, 0xa0000000, ((x & 128) << 24) | ((y & 128) << 22));
	UPDATE32(0xc14, 0xffff, s->rx.x | (rx_y & 63) << 10);
	UPDATE32(0xca0, 0xf0000000, (rx_y & 0x3c0) << 22);
}

/* Zero when corrected, one when the measurements did not agree and the
 * factory defaults stand, negative when the card stopped answering. */
static int
calibrate(struct rtl *d, unsigned path)
{
	struct snapshot saved;
	struct sample results[3];
	unsigned i, j, valid = 0, start_slot = d->h2c_slot;
	const struct sample *best = NULL;

	if (h2c(d, WLAN_CALIB, 1, 0, 0, 0) || save(d, &saved)) {
		/* If BEGIN was posted, pair it with END even on timeout. */
		if (d->h2c_slot != start_slot)
			(void)h2c(d, WLAN_CALIB, 0, 0, 0, 0);
		return -1;
	}
	W8(0x522, 0xff);
	UPDATE8(0x550, 8, 0);
	UPDATE8(0x551, 8, 0);
	UPDATE8(0x40, 0x20, 0);
	for (i = 0; i < COUNT(adda); i++)
		W32(adda[i], 0x01c00014);
	UPDATE32(0xa04, 0, 0x0f000000);
	W32(0xc04, 0x03a05600);
	W32(0xc08, 0x000800e4);
	W32(0x874, 0x22204000);
	UPDATE32(IQK, 0xffffff00, 0);
	rtl_rf_write(d, 0xef, saved.rf[RF_LUT] | 0x80000);
	rtl_rf_write(d, 0xed, saved.rf[RF_SWITCH] | 0x20);
	rtl_rf_write(d, 0x43, 0x60fbd);

	/* Only compare complete runs. A failed attempt is not a zero sample. */
	for (i = 0; i < COUNT(results) && !best; i++) {
		struct sample *current = &results[valid];

		if (trial(d, path, current))
			continue;
		for (j = 0; j < valid; j++) {
			if (consistent(results[j].tx, current->tx) &&
			    consistent(results[j].rx, current->rx)) {
				best = &results[j];
				break;
			}
		}
		valid++;
	}
	restore(d, &saved);
	if (h2c(d, WLAN_CALIB, 0, 0, 0, 0))
		return -1;
	if (!best || !(R32(0xc80) >> 22))
		return 1;
	apply(d, best);
	return 0;
}

/* Give the antenna to Wi-Fi alone: the switch in the fixed position for it
 * (0 main, 0x280 auxiliary) and the Bluetooth grant forced low. MEECHO has
 * no Bluetooth host, so nobody is there to share it with. Left as the MAC
 * table and the calibration leave it, with 0x764 bits 12:11 at 3, the grant
 * is forced to Bluetooth and the receiver hears nothing at all: that is what
 * the first run on a card did. rtl_radio_release() gives it back. */
void
rtl_antenna(struct rtl *d, unsigned aux)
{
	d->aux = aux;
	UPDATE8(0x64, 1, aux);
	W32(ANT_SEL, aux ? 0x280 : 0);
	UPDATE32(GNT_BT, 0x1800, 0x0800);
}

int
rtl_radio_setup(struct rtl *d, uint8_t bt_opt)
{
	unsigned aux = !!(bt_opt & 0x40), path = (bt_opt & 1) ? 0x280 : 0;
	int r;

	d->h2c_slot = 0;
	d->coex_active = 1;
	d->step = "the radio's calibration";
	d->bt_opt = bt_opt;
	r = calibrate(d, path);
	/* The loop closes through one of the ways only. */
	if (r > 0)
		r = calibrate(d, path ^ 0x280);
	/* Without the correction the image rejection is worse, which costs a
	 * listener range.  A transmitter would put it on the air: refuse. */
	if (r < 0 || (r > 0 && d->ssid_len))
		return -1;
	d->uncalibrated = r > 0;
	d->step = "Bluetooth coexistence";

	W8(0x790, 5);
	W8(0x778, 1);
	UPDATE8(0x40, 0x10, 0x28);
	rtl_rf_write(d, 1, 0x780);
	/* BT TRx mask. Firmware expects value, then address in the next
	 * request (its fourth argument is in the extension mailbox). */
	if (h2c(d, BT_MP_OPER, 0, 0x0d, 0x15, 0))
		return -1;
	d->delay(200000);
	if (h2c(d, BT_MP_OPER, 1, 0x0c, 0, 0x3c) ||
	    h2c(d, BT_GRANT, 0, 0, 0, 0))
		return -1;

	W8(0x76e, 4);
	UPDATE32(0x64, 0x1100001, 0x20000000);
	UPDATE8(0x39, 0, 8);
	W8(0x974, 0xff);
	UPDATE8(0x944, 0, 3);
	W8(0x930, 0x77);
	UPDATE8(0x4e, 0x40, 0x80);
	UPDATE8(0x4f, 1, 0);
	if (h2c(d, ANT_INV, aux, 0, 0, 0))
		return -1;
	if (h2c(d, PS_TDMA, 8, 0, 0, 0))
		return -1;
	W32(0x6c0, 0x55555555);
	W32(0x6c4, 0x55555555);
	W32(0x6c8, 0xffffff);
	W32(0x6cc, 3);
	if (h2c(d, BT_INFO, 1, 0, 0, 0) || h2c(d, BT_WLANACT, 0, 0, 0, 0))
		return -1;
	rtl_antenna(d, aux);
	return 0;
}

void
rtl_radio_release(struct rtl *d)
{
	if (!d->coex_active)
		return;
	d->coex_active = 0;
	/* Return the grant before the MCU goes away. A hung mailbox must
	 * not leave the antenna reserved for an inactive Wi-Fi interface. */
	if (R8(0x80) & 0x40)
		(void)h2c(d, BT_GRANT, 1, 0, 0, 0);
	W32(GNT_BT, 0x1800);
}
