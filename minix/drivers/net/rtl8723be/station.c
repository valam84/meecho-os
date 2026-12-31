/* SPDX-License-Identifier: BSD-2-Clause */
/* Single station, 20 MHz legacy rates. One tick per ~150 ms. */
#include <string.h>
#include <openssl/crypto.h>
#include "rtl.h"

void
rtl_leave(struct rtl *d)
{
	d->state = SCAN;
	d->age = 0;
	wpa_clear(&d->sm);
	OPENSSL_cleanse(&d->pair, sizeof(d->pair));
	OPENSSL_cleanse(d->group, sizeof(d->group));
	wcn_bss_init(&d->seen);
	if (d->running)
		rtl_tune(d, 1, NULL);
}

static int
supplicant(struct rtl *d)
{
	uint8_t own[WPA_RSNIE_LEN];
	const uint8_t *ie = d->ap.ies;
	size_t n = d->ap.ies_len, len;

	while (n >= 2) {
		len = ie[1] + 2;
		if (len > n)
			break;
		if (ie[0] == 48) {
			wpa_rsnie(own, sizeof(own), 0);
			return wpa_init(&d->sm, d->sta.self, d->sta.bssid,
			    d->pmk, own, sizeof(own), ie, len, d->random, NULL);
		}
		n -= len;
		ie += len;
	}
	return -1;
}

static void
join(struct rtl *d)
{
	uint8_t rates[WCN_RATES_MAX], f[64];
	const struct wcn_bss *b;
	unsigned mask;
	int n;

	/* Listening only: go round again and keep the table, so that every
	 * network is reported once and not once a round. */
	if (!d->ssid_len) {
		rtl_tune(d, 1, NULL);
		return;
	}
	mask = d->secure ? WCN_BIT(WCN_SEC_WPA2_PSK) |
	    WCN_BIT(WCN_SEC_WPA2_WPA3) : WCN_BIT(WCN_SEC_OPEN);
	b = wcn_bss_best(&d->seen, d->ssid, d->ssid_len, mask);
	if (!b)
		goto restart;
	d->ap = *b;
	d->ap.wmm = 0;	/* non-QoS, one shared management/data sequence */
	memcpy(d->sta.bssid, b->bssid, 6);
	n = wcn_rates_join(b, 0, rates, sizeof(rates));
	if (n <= 0 || (d->secure && supplicant(d)))
		goto restart;
	/* Hardware indices for 1 Mbps DSSS and 6 Mbps OFDM. */
	if (memchr(rates, 2, n))
		d->rate = 0;
	else if (memchr(rates, 12, n))
		d->rate = 4;
	else
		goto restart;
	if (rtl_tune(d, b->chan, d->sta.bssid) ||
	    rtl_send(d, f, wcn_build_auth(&d->sta, f, sizeof(f))))
		goto restart;
	d->state = AUTH;
	d->age = 0;
	return;
restart:
	rtl_leave(d);
}

/* A round over all channels is over. True when the other way to the antenna
 * has not been listened to yet: then nothing is decided. */
static int
survey(struct rtl *d)
{
	unsigned other = !d->aux, fresh = !(d->tried & 1u << other);

	d->heard[d->aux] = d->frames - d->mark;
	d->mark = d->frames;
	if (d->tried != 3)
		d->survey(d);
	d->tried |= 1u << d->aux;
	if (fresh || !d->heard[d->aux] || d->heard[other] > d->heard[d->aux])
		rtl_antenna(d, other);
	return fresh;
}

void
rtl_tick(struct rtl *d)
{
	if (!d->running)
		return;
	d->ticks++;
	if (d->state == SCAN) {
		if (d->channel < RTL_LAST_CHAN)
			rtl_tune(d, d->channel + 1, NULL);
		else if (survey(d))
			rtl_tune(d, 1, NULL);
		else
			join(d);
	} else if (++d->age > (d->state == KEYS ? 60u : 24u))
		rtl_leave(d);
}

static void
management(struct rtl *d, const uint8_t *f, size_t n, int rssi)
{
	struct wcn_bss b;
	struct wcn_auth_resp a;
	struct wcn_assoc_resp r;
	struct wcn_assoc_opts opts = {0};
	uint8_t req[512];
	uint16_t reason;
	int disassoc;

	if (f[1] & (WCN_FC1_TODS | WCN_FC1_FROMDS | WCN_FC1_PROTECTED))
		return;
	if (f[0] == WCN_FC_BEACON || f[0] == WCN_FC_PROBE_RESP) {
		if (wcn_bss_parse(f, n, d->channel, rssi, d->ticks, &b) ||
		    b.chan != d->channel || !(b.capab & WCN_CAP_ESS) ||
		    (b.bssid[0] & 1) || memcmp(f + 10, b.bssid, 6))
			return;
		if (d->state == SCAN) {
			if (!wcn_bss_find(&d->seen, b.bssid))
				d->report(&b);
			/* Ineligible RSN variants must not hide a usable BSS
			 * with the same SSID and weaker signal. */
			if (!d->secure || (b.rsn.valid && !b.pmf_required &&
			    b.rsn.group == WCN_CIPHER_CCMP &&
			    (b.rsn.akm & WCN_BIT(WCN_AKM_PSK))))
				wcn_bss_update(&d->seen, &b);
		} else if (d->state == ONLINE &&
		    !memcmp(d->sta.bssid, b.bssid, 6))
			d->age = 0;
		return;
	}
	if (d->state == SCAN)
		return;
	if (!wcn_parse_leave(&d->sta, f, n, &reason, &disassoc)) {
		rtl_leave(d);
	} else if (d->state == AUTH && !wcn_parse_auth(&d->sta, f, n, &a)) {
		if (d->secure) {
			opts.rsn_ie = d->sm.own_ie;
			opts.rsn_len = d->sm.own_ie_len;
		}
		if (a.alg || a.seq != 2 || a.status || rtl_send(d, req,
		    wcn_build_assoc(&d->sta, &d->ap, &opts, req, sizeof(req)))) {
			rtl_leave(d);
			return;
		}
		d->state = ASSOC;
		d->age = 0;
	} else if (d->state == ASSOC && f[0] == WCN_FC_ASSOC_RESP &&
	    !wcn_parse_assoc(&d->sta, f, n, &r)) {
		if (r.status)
			rtl_leave(d);
		else
			d->state = d->secure ? KEYS : ONLINE;
		d->age = 0;
	}
}

static int
data_tx(struct rtl *d, const uint8_t *eth, size_t len, int protect)
{
	uint8_t f[RTL_BUF];
	size_t n;

	n = wcn_nwifi_tx(&d->sta, eth, len, protect, f, sizeof(f));
	if (!n)
		return -1;
	f[22] = d->sta.seq << 4;
	f[23] = d->sta.seq >> 4;
	d->sta.seq = (d->sta.seq + 1) & 4095;
	if (protect)
		n = rtl_encrypt(&d->pair, f, n, sizeof(f));
	return rtl_send(d, f, n);
}

/* A positive return asks libnetdriver to retry when a descriptor frees. */
int
rtl_output(struct rtl *d, const uint8_t *eth, size_t n)
{
	if (d->state != ONLINE || n < 14 || n > RTL_ETH ||
	    (eth[12] == 0x88 && eth[13] == 0x8e))
		return -1;
	return data_tx(d, eth, n, d->secure);
}

static void
install(struct rtl_key *k, const uint8_t *tk, uint64_t rsc)
{
	unsigned i;

	if (k->valid && !CRYPTO_memcmp(k->tk, tk, 16)) {
		for (i = 0; i < 16; i++)
			if (k->rx[i] < rsc)
				k->rx[i] = rsc;
		return;
	}
	memcpy(k->tk, tk, 16);
	k->valid = 1;
	k->tx = 0;
	for (i = 0; i < 16; i++)
		k->rx[i] = rsc;
}

static void
eapol(struct rtl *d, const struct wcn_rx *r, int protected)
{
	struct wpa_out o;
	uint8_t eth[14 + WPA_FRAME_MAX];
	uint64_t rsc = 0;
	unsigned i;

	/* An AP can repeat clear pairwise M3 when M4 was lost. Group
	 * rekey messages must always arrive under the pairwise cipher. */
	if (!d->secure || r->plen < WPA_HDR_LEN ||
	    (!protected && !(r->payload[6] & 8)) ||
	    memcmp(r->sa, d->sta.bssid, 6) ||
	    memcmp(r->da, d->sta.self, 6) || wpa_rx(&d->sm, r->payload, r->plen, &o))
		return;
	memcpy(eth, d->sta.bssid, 6);
	memcpy(eth + 6, d->sta.self, 6);
	eth[12] = 0x88;
	eth[13] = 0x8e;
	memcpy(eth + 14, o.frame, o.len);
	/* M4 precedes key installation. A protected rekey uses the old TK. */
	if (!o.len || data_tx(d, eth, 14 + o.len, protected)) {
		rtl_leave(d);
		goto out;
	}
	if (o.set_ptk)
		install(&d->pair, o.tk, 0);
	if (o.set_gtk) {
		if (o.gtk_idx >= RTL_GROUPS || o.gtk_len != 16) {
			rtl_leave(d);
			goto out;
		}
		for (i = 0; i < 6; i++)
			rsc |= (uint64_t)o.rsc[i] << (8 * i);
		/* Retire the previous GTK. If only the key ID changed, carry
		 * the old replay counters forward across the move. */
		for (i = 0; i < RTL_GROUPS; i++) {
			if (i == o.gtk_idx || !d->group[i].valid)
				continue;
			if (!CRYPTO_memcmp(d->group[i].tk, o.gtk, 16))
				d->group[o.gtk_idx] = d->group[i];
			OPENSSL_cleanse(&d->group[i], sizeof(d->group[i]));
		}
		install(&d->group[o.gtk_idx], o.gtk, rsc);
	}
	if (o.done && d->pair.valid && wpa_authorized(&d->sm)) {
		d->state = ONLINE;
		d->age = 0;
	}
out:
	wpa_out_clear(&o);
}

void
rtl_input(struct rtl *d, uint8_t *f, size_t n, int rssi)
{
	struct wcn_rx r;
	uint8_t eth[RTL_ETH];
	unsigned id, h;
	int protected, group;

	if (n < 24 || n > RTL_BUF || (f[1] & 0x84) || (f[22] & 15))
		return;	/* No fragments or HT control. */
	if (!(f[0] & 0x0f)) {
		management(d, f, n, rssi);
		return;
	}
	group = f[4] & 1;
	if ((d->state != KEYS && d->state != ONLINE) ||
	    (f[0] != WCN_FC_DATA && f[0] != WCN_FC_QOS_DATA) ||
	    (f[1] & 3) != WCN_FC1_FROMDS || memcmp(f + 10, d->sta.bssid, 6) ||
	    (!group && memcmp(f + 4, d->sta.self, 6)))
		return;
	protected = !!(f[1] & WCN_FC1_PROTECTED);
	if (protected) {
		h = f[0] == WCN_FC_QOS_DATA ? 26 : 24;
		if (n <= h + 16)
			return;
		id = group ? f[h + 3] >> 6 : 0;
		n = rtl_decrypt(group ? &d->group[id] : &d->pair, id, f, n);
		if (!n)
			return;
	}
	if (wcn_nwifi_rx(f, n, d->sta.self, &r) != WCN_RX_OK)
		return;
	if (r.type == WCN_ETHERTYPE_EAPOL)
		eapol(d, &r, protected);
	else if (d->state == ONLINE && protected == d->secure &&
	    (n = wcn_rx_eth(&r, eth, sizeof(eth))) != 0)
		d->deliver(eth, n);
}
