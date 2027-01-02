/* CNG streaming hashes. The compression functions are those in libc.
 * Provider handles and hash handles have independent lifetimes. */
#include "winrun.h"
#include <md5.h>
#include <sha1.h>
#include <sha2.h>
#include <stdlib.h>
#include <string.h>

#define INVALID_HANDLE 0xc0000008
#define INVALID_PARAMETER 0xc000000d
#define NO_MEMORY 0xc0000017
#define TOO_SMALL 0xc0000023
#define NOT_SUPPORTED 0xc00000bb
#define NOT_FOUND 0xc0000225

static const struct algorithm {
	const wc *name;
	u32 digest, block;
} algs[] = {
	{ u"MD5", 16, 64 }, { u"SHA1", 20, 64 }, { u"SHA256", 32, 64 },
	{ u"SHA384", 48, 128 }, { u"SHA512", 64, 128 }
};

union context {
	MD5_CTX md5;
	SHA1_CTX sha1;
	SHA256_CTX sha256;
	SHA384_CTX sha384;
	SHA512_CTX sha512;
};

struct handle {
	struct handle *next;
	const struct algorithm *alg;
	union context *ctx;
	int allocated, reusable, finished;
};
static struct handle *handles;

static struct handle *
lookup(HANDLE h)
{
	struct handle *p;

	for (p = handles; p; p = p->next)
		if (p == h)
			return p;
	return NULL;
}

static W u32
BCryptOpenAlgorithmProvider(HANDLE *out, const wc *name, const wc *impl, u32 flags)
{
	size_t i;
	struct handle *p;
	LOCKED;

	if (!out || !name)
		return INVALID_PARAMETER;
	*out = NULL;
	if ((flags & ~0x20u) || (impl && cmpi16(impl, u"Microsoft Primitive Provider")))
		return NOT_SUPPORTED;
	for (i = 0; i < NELEM(algs); i++)
		if (!cmpi16(name, algs[i].name))
			break;
	if (i == NELEM(algs))
		return NOT_FOUND;
	if (!(p = calloc(1, sizeof(*p))))
		return NO_MEMORY;
	p->alg = algs + i;
	p->reusable = flags & 0x20;
	p->next = handles;
	*out = handles = p;
	return 0;
}

static W u32
BCryptGetProperty(HANDLE h, const wc *name, void *out, u32 size, u32 *used, u32 flags)
{
	struct handle *p;
	u32 n, value;
	const void *data = &value;
	LOCKED;

	if (!(p = lookup(h)))
		return INVALID_HANDLE;
	if (!name || !used || flags)
		return INVALID_PARAMETER;
	n = sizeof(value);
	if (!cmpi16(name, u"ObjectLength"))
		value = sizeof(union context);
	else if (!cmpi16(name, u"HashDigestLength"))
		value = p->alg->digest;
	else if (!cmpi16(name, u"HashBlockLength"))
		value = p->alg->block;
	else if (!cmpi16(name, u"AlgorithmName")) {
		data = p->alg->name;
		n = (len16(data) + 1) * 2;
	} else
		return NOT_SUPPORTED;
	*used = n;
	if (out) {
		if (size < n)
			return TOO_SMALL;
		memcpy(out, data, n);
	}
	return 0;
}

static void
begin(struct handle *p)
{
	switch (p->alg->digest) {
	case 16: MD5Init(&p->ctx->md5); break;
	case 20: SHA1Init(&p->ctx->sha1); break;
	case 32: SHA256_Init(&p->ctx->sha256); break;
	case 48: SHA384_Init(&p->ctx->sha384); break;
	case 64: SHA512_Init(&p->ctx->sha512); break;
	}
	p->finished = 0;
}

static W u32
BCryptCreateHash(HANDLE h, HANDLE *out, void *buf, u32 len, const void *key,
    u32 keylen, u32 flags)
{
	struct handle *alg, *p;
	LOCKED;

	if (!out)
		return INVALID_PARAMETER;
	*out = NULL;
	if (!(alg = lookup(h)) || alg->ctx)
		return INVALID_HANDLE;
	if (keylen || (flags & ~0x20u))
		return NOT_SUPPORTED;
	if (buf && len < sizeof(union context))
		return TOO_SMALL;
	if ((!buf && len) || ((uintptr_t)buf % _Alignof(union context)))
		return INVALID_PARAMETER;
	if (!(p = calloc(1, sizeof(*p))))
		return NO_MEMORY;
	p->ctx = buf ? buf : calloc(1, sizeof(*p->ctx));
	if (!p->ctx) {
		free(p);
		return NO_MEMORY;
	}
	p->alg = alg->alg;
	p->allocated = !buf;
	p->reusable = alg->reusable || (flags & 0x20);
	begin(p);
	p->next = handles;
	*out = handles = p;
	return 0;
}

static W u32
BCryptHashData(HANDLE h, const u8 *buf, u32 len, u32 flags)
{
	struct handle *p;
	LOCKED;

	if (!(p = lookup(h)) || !p->ctx)
		return INVALID_HANDLE;
	if ((!buf && len) || flags || p->finished)
		return INVALID_PARAMETER;
	if (!len)
		return 0;
	switch (p->alg->digest) {
	case 16: MD5Update(&p->ctx->md5, buf, len); break;
	case 20: SHA1Update(&p->ctx->sha1, buf, len); break;
	case 32: SHA256_Update(&p->ctx->sha256, buf, len); break;
	case 48: SHA384_Update(&p->ctx->sha384, buf, len); break;
	case 64: SHA512_Update(&p->ctx->sha512, buf, len); break;
	}
	return 0;
}

static W u32
BCryptFinishHash(HANDLE h, u8 *out, u32 size, u32 flags)
{
	struct handle *p;
	LOCKED;

	if (!(p = lookup(h)) || !p->ctx)
		return INVALID_HANDLE;
	if (!out || size != p->alg->digest || flags || p->finished)
		return INVALID_PARAMETER;
	switch (size) {
	case 16: MD5Final(out, &p->ctx->md5); break;
	case 20: SHA1Final(out, &p->ctx->sha1); break;
	case 32: SHA256_Final(out, &p->ctx->sha256); break;
	case 48: SHA384_Final(out, &p->ctx->sha384); break;
	case 64: SHA512_Final(out, &p->ctx->sha512); break;
	}
	p->finished = 1;
	if (p->reusable)
		begin(p);
	return 0;
}

static u32
drop(HANDLE h, int hash)
{
	struct handle *p, **q;
	LOCKED;

	for (q = &handles; (p = *q); q = &p->next)
		if (h == p && !!p->ctx == hash) {
			*q = p->next;
			if (p->ctx)
				memset(p->ctx, 0, sizeof(*p->ctx));
			if (p->allocated)
				free(p->ctx);
			free(p);
			return 0;
		}
	return INVALID_HANDLE;
}

static W u32 BCryptDestroyHash(HANDLE h) { return drop(h, 1); }
static W u32 BCryptCloseAlgorithmProvider(HANDLE h, u32 flags)
{ return flags ? INVALID_PARAMETER : drop(h, 0); }

const struct export bcrypt_exports[] = {
	F(BCryptOpenAlgorithmProvider), F(BCryptGetProperty),
	F(BCryptCreateHash), F(BCryptHashData), F(BCryptFinishHash),
	F(BCryptDestroyHash), F(BCryptCloseAlgorithmProvider), END
};
