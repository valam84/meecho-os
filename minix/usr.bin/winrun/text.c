/* UTF-8 inside, UTF-16 outside.  A bad sequence becomes U+FFFD. */
#include "winrun.h"
#include <stdlib.h>
#include <string.h>

/*
 * Convert n bytes and return the length of the result in units, whether or
 * not it fitted into room units; with room 0 only count.
 */
size_t
to16(const char *s, size_t n, wc *d, size_t room)
{
	const u8 *p = (const u8 *)s, *e = p + n;
	size_t out = 0;

	while (p < e) {
		u32 c = *p++, min = 0;
		int more = 0;

		if (c >= 0xf0 && c < 0xf5) c &= 7, more = 3, min = 0x10000;
		else if (c >= 0xe0 && c < 0xf0) c &= 15, more = 2, min = 0x800;
		else if (c >= 0xc2 && c < 0xe0) c &= 31, more = 1, min = 0x80;
		else if (c >= 0x80) c = 0xfffd;
		while (more > 0 && p < e && (*p & 0xc0) == 0x80)
			c = c << 6 | (*p++ & 63), more--;
		if (more > 0 || c < min || c > 0x10ffff ||
		    (c >= 0xd800 && c < 0xe000))
			c = 0xfffd;
		if (c >= 0x10000) {
			if (out + 1 < room) {
				d[out] = 0xd800 + ((c - 0x10000) >> 10);
				d[out + 1] = 0xdc00 + ((c - 0x10000) & 0x3ff);
			}
			out += 2;
		} else {
			if (out < room)
				d[out] = c;
			out++;
		}
	}
	return out;
}

size_t
to8(const wc *s, size_t n, char *d, size_t room)
{
	size_t i, out = 0;

	for (i = 0; i < n; i++) {
		u32 c = s[i];
		char b[4];
		int k = 0;

		if (c >= 0xd800 && c < 0xdc00 && i + 1 < n &&
		    s[i + 1] >= 0xdc00 && s[i + 1] < 0xe000)
			c = 0x10000 + ((c - 0xd800) << 10) +
			    (s[++i] - 0xdc00);
		else if (c >= 0xd800 && c < 0xe000)
			c = 0xfffd;
		if (c < 0x80) b[k++] = c;
		else if (c < 0x800) {
			b[k++] = 0xc0 | c >> 6;
			b[k++] = 0x80 | (c & 63);
		} else if (c < 0x10000) {
			b[k++] = 0xe0 | c >> 12;
			b[k++] = 0x80 | (c >> 6 & 63);
			b[k++] = 0x80 | (c & 63);
		} else {
			b[k++] = 0xf0 | c >> 18;
			b[k++] = 0x80 | (c >> 12 & 63);
			b[k++] = 0x80 | (c >> 6 & 63);
			b[k++] = 0x80 | (c & 63);
		}
		if (out + k <= room)
			memcpy(d + out, b, k);
		out += k;
	}
	return out;
}

size_t
len16(const wc *s)
{
	size_t n = 0;

	while (s[n])
		n++;
	return n;
}

wc *
dup16(const char *s)
{
	size_t n, len;
	wc *d;

	if (s == NULL)
		return NULL;
	len = strlen(s) + 1;
	n = to16(s, len, NULL, 0);
	if ((d = malloc(n * 2)) == NULL)
		die("out of memory");
	to16(s, len, d, n);
	return d;
}

char *
dup8(const wc *s)
{
	size_t n, len;
	char *d;

	if (s == NULL)
		return NULL;
	len = len16(s) + 1;
	n = to8(s, len, NULL, 0);
	if ((d = malloc(n)) == NULL)
		die("out of memory");
	to8(s, len, d, n);
	return d;
}

/* Case: Latin, Greek and Cyrillic, which is what file names here hold. */
wc
upper16(wc c)
{
	if ((c >= 'a' && c <= 'z') || (c >= 0xe0 && c <= 0xfe && c != 0xf7) ||
	    (c >= 0x3b1 && c <= 0x3c9 && c != 0x3c2) ||
	    (c >= 0x430 && c <= 0x44f))
		return c - 32;
	if (c >= 0x450 && c <= 0x45f)
		return c - 80;
	if (((c >= 0x100 && c <= 0x12f) || (c >= 0x14a && c <= 0x177) ||
	    (c >= 0x460 && c <= 0x481) || (c >= 0x48a && c <= 0x4bf) ||
	    (c >= 0x4d0 && c <= 0x52f)) && (c & 1))
		return c - 1;
	return c;
}

wc
lower16(wc c)
{
	if ((c >= 'A' && c <= 'Z') || (c >= 0xc0 && c <= 0xde && c != 0xd7) ||
	    (c >= 0x391 && c <= 0x3a9 && c != 0x3a2) ||
	    (c >= 0x410 && c <= 0x42f))
		return c + 32;
	if (c >= 0x400 && c <= 0x40f)
		return c + 80;
	if (upper16(c + 1) == c && !(c & 1))
		return c + 1;
	return c;
}

int
cmpi16(const wc *a, const wc *b)
{
	while (*a && upper16(*a) == upper16(*b))
		a++, b++;
	return (int)upper16(*a) - (int)upper16(*b);
}
