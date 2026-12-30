/* SPDX-License-Identifier: BSD-2-Clause */
/* IEEE 802.11 CCMP-128, three-address data MPDUs. EVP verifies the MIC
 * before we publish any plaintext or advance a replay counter. */
#include <string.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include "rtl.h"

static int
ccm(int enc, const uint8_t *key, const uint8_t *f, size_t h,
    uint64_t pn, uint8_t *dst, const uint8_t *src, int n, uint8_t *tag)
{
	uint8_t nonce[13], aad[24];
	EVP_CIPHER_CTX *ctx;
	int i, len, ok;

	nonce[0] = h == 26 ? f[24] & 15 : 0;
	memcpy(nonce + 1, f + 10, 6);
	for (i = 0; i < 6; i++)
		nonce[12 - i] = pn >> (8 * i);
	aad[0] = f[0] & 0x8f;
	aad[1] = f[1] & 0xc7;
	memcpy(aad + 2, f + 4, 18);
	aad[20] = f[22] & 15;
	aad[21] = 0;
	aad[22] = nonce[0];
	aad[23] = 0;

	ctx = EVP_CIPHER_CTX_new();
	if (ctx == NULL)
		return 0;
	ok = EVP_CipherInit_ex(ctx, EVP_aes_128_ccm(), NULL, NULL, NULL, enc) &&
	    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_CCM_SET_IVLEN, 13, NULL) &&
	    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_CCM_SET_TAG, 8, enc ? NULL : tag) &&
	    EVP_CipherInit_ex(ctx, NULL, NULL, key, nonce, enc) &&
	    EVP_CipherUpdate(ctx, NULL, &len, NULL, n) &&
	    EVP_CipherUpdate(ctx, NULL, &len, aad, h - 2) &&
	    EVP_CipherUpdate(ctx, dst, &len, src, n) && len == n;
	if (enc && ok)
		ok = EVP_CipherFinal_ex(ctx, dst + n, &len) &&
		    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_CCM_GET_TAG, 8, tag);
	EVP_CIPHER_CTX_free(ctx);
	return ok;
}

size_t
rtl_encrypt(struct rtl_key *k, uint8_t *f, size_t n, size_t cap)
{
	uint8_t *iv = f + 24;
	uint64_t pn;
	unsigned i;

	if (!k->valid || n <= 24 || n > RTL_BUF - 16 || n + 16 > cap ||
	    k->tx >= RTL_PN_MAX || f[0] != WCN_FC_DATA)
		return 0;
	pn = ++k->tx;	/* Never reuse a PN, even on a queue or EVP failure. */
	f[1] |= WCN_FC1_PROTECTED;
	memmove(iv + 8, iv, n - 24);
	iv[0] = pn;
	iv[1] = pn >> 8;
	iv[2] = 0;
	iv[3] = 0x20;
	for (i = 2; i < 6; i++)
		iv[2 + i] = pn >> (8 * i);
	if (!ccm(1, k->tk, f, 24, pn, iv + 8, iv + 8, n - 24, f + n + 8))
		return 0;
	return n + 16;
}

size_t
rtl_decrypt(struct rtl_key *k, unsigned id, uint8_t *f, size_t n)
{
	uint8_t plain[RTL_BUF], *iv;
	size_t h, len;
	unsigned i, tid;
	uint64_t pn;

	if (!k->valid || n <= 40 || n > RTL_BUF || !(f[1] & WCN_FC1_PROTECTED))
		return 0;
	h = f[0] == WCN_FC_QOS_DATA ? 26 : 24;
	if (n <= h + 16 || (h == 26 && (f[24] & 0x80)))
		return 0;
	tid = h == 26 ? f[24] & 15 : 0;
	iv = f + h;
	if (iv[2] || iv[3] != (0x20 | id << 6))
		return 0;
	pn = iv[0] | iv[1] << 8;
	for (i = 2; i < 6; i++)
		pn |= (uint64_t)iv[i + 2] << (8 * i);
	len = n - h - 16;
	if (pn <= k->rx[tid] ||
	    !ccm(0, k->tk, f, h, pn, plain, iv + 8, len, f + n - 8))
		return 0;
	k->rx[tid] = pn;
	memcpy(iv, plain, len);
	OPENSSL_cleanse(plain, len);
	f[1] &= ~WCN_FC1_PROTECTED;
	return h + len;
}
