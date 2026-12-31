/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RTL8723BE_H
#define RTL8723BE_H

#include "wcn_mlme.h"
#include "wcn_wpa.h"

#define RTL_FW_SIZE 31762
#define RTL_RX 64
#define RTL_TX 16
#define RTL_BUF 2048
#define RTL_ETH 1518
#define RTL_PN_MAX UINT64_C(0xffffffffffff)
#define RTL_GROUPS 4
#define RTL_LAST_CHAN 11
#define RTL_BE 0
#define RTL_MG 1

/* Coherent, page-aligned, physically contiguous DMA32, little endian. */
struct rtl_dma {
	volatile uint32_t rx[RTL_RX][8];
	volatile uint32_t tx[2][RTL_TX][16];
	uint8_t in[RTL_RX][RTL_BUF];
	uint8_t out[2][RTL_TX][RTL_BUF];
};

struct rtl_key {
	uint8_t tk[16];
	int valid;
	uint64_t tx, rx[16];
};

enum rtl_state { SCAN, AUTH, ASSOC, KEYS, ONLINE };

struct rtl {
	uint32_t (*read)(unsigned reg, unsigned width);
	void (*write)(unsigned reg, unsigned width, uint32_t value);
	void (*delay)(unsigned us);
	void (*report)(const struct wcn_bss *);
	void (*deliver)(const uint8_t *, size_t);
	/* Lets the card reach memory; called when every address is set. */
	void (*master)(void);
	/* The end of a scan round that was needed to choose an antenna. */
	void (*survey)(struct rtl *);
	wpa_random_fn random;
	struct rtl_dma *dma;
	uint32_t pa;
	unsigned rx, tx[2], channel, rate;
	int running, transmitting;
	unsigned h2c_slot;
	int coex_active;
	struct wcn_sta sta;
	struct wcn_bss_table seen;
	struct wcn_bss ap;
	enum rtl_state state;
	unsigned ticks, age;
	uint8_t ssid[32], pmk[32];
	size_t ssid_len;	/* zero: listen only, never transmit */
	/* The step rtl_start was at when it gave up, and what it read there:
	 * a card that is refused has to say why, there is no debugger. */
	const char *step;
	unsigned detail;
	int uncalibrated;	/* listening with the factory defaults */
	unsigned frames;	/* complete frames without a CRC error */
	unsigned filled, reports; /* RX descriptors, those from the firmware */
	uint32_t events;	/* every interrupt cause seen */
	uint32_t rf_chan;	/* RF 0x18 without the channel */
	/* The two ways to the antenna, 0 main and 1 auxiliary. The card's
	 * memory names one, and laptops are known where it names the wrong
	 * one: a round of the scan on each decides. */
	unsigned aux, tried, heard[2], mark;
	uint8_t bt_opt;
	struct rtl_iqk {	/* the last IQ measurement on each way */
		uint8_t stage;
		uint32_t x, y, status;
	} iqk[2];
	int secure;
	struct wpa_sm sm;
	struct rtl_key pair, group[RTL_GROUPS];
};

/* rtl_start returns zero on success. The caller owns PCI bus mastering. */
int rtl_firmware(const uint8_t *, size_t);
int rtl_verified(const uint8_t *, size_t);
int rtl_start(struct rtl *, const uint8_t *, size_t);
void rtl_stop(struct rtl *);
int rtl_tune(struct rtl *, unsigned, const uint8_t *);
int rtl_send(struct rtl *, const uint8_t *, size_t);
void rtl_antenna(struct rtl *, unsigned);
uint32_t rtl_rf_read(struct rtl *, unsigned);
void rtl_air(struct rtl *, uint32_t[16]);
void rtl_poll(struct rtl *);
void rtl_tick(struct rtl *);
void rtl_leave(struct rtl *);
void rtl_input(struct rtl *, uint8_t *, size_t, int);
int rtl_output(struct rtl *, const uint8_t *, size_t);
size_t rtl_encrypt(struct rtl_key *, uint8_t *, size_t, size_t);
size_t rtl_decrypt(struct rtl_key *, unsigned, uint8_t *, size_t);

#endif
