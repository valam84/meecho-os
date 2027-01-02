/* Path manipulation works on the caller's UTF-16 buffer, including UNC
 * paths, even though the file system only implements drive C. */
#include "winrun.h"
#include <sys/param.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>

static W wc *
PathFindFileNameW(wc *s)
{
	wc *base = s;

	for (; *s; s++)
		if ((*s == '\\' || *s == '/' || *s == ':') &&
		    s[1] && s[1] != '\\' && s[1] != '/')
			base = s + 1;
	return base;
}

static W wc *
PathFindExtensionW(wc *s)
{
	wc *dot = NULL;

	for (; *s; s++)
		if (*s == '.')
			dot = s;
		else if (*s == '\\' || *s == ' ')
			dot = NULL;
	return dot ? dot : s;
}

static W void PathRemoveExtensionW(wc *s) { *PathFindExtensionW(s) = 0; }

static W BOOL
PathRemoveFileSpecW(wc *s)
{
	wc *p = s, *end;

	if (p[0] && p[1] == ':')
		p += 2;
	if (*p == '\\')
		p++;
	if (p == s + 1 && *p == '\\')
		p++;
	end = p;
	for (; *p; p++)
		if (*p == '\\')
			end = p;
	*end = 0;
	return end != p;
}

static W BOOL
PathFileExistsW(const wc *s)
{
	char *name, *path;
	int ok;

	if (!s || !*s)
		return 0;
	name = dup8(s);
	path = unix_path(name);
	ok = access(path, F_OK) == 0;
	free(path);
	free(name);
	return ok;
}

static W BOOL
PathIsNetworkPathW(const wc *s)
{
	return s && s[0] == '\\' && s[1] == '\\';
}

/* A semicolon separates patterns. Keep the last star as a restart point
 * instead of recursing once per possible match. */
BOOL
match_spec(const wc *file, const wc *spec)
{
	const wc *s, *p, *end, *star, *next;

	do {
		while (*spec == ' ')
			spec++;
		for (end = spec; *end && *end != ';'; end++)
			continue;
		if (end - spec == 3 && spec[0] == '*' && spec[1] == '.' && spec[2] == '*')
			return 1;
		s = file;
		p = spec;
		star = next = NULL;
		while (*s) {
			if (p < end && *p == '*') {
				star = ++p;
				next = s;
			} else if (p < end && (*p == '?' || upper16(*p) == upper16(*s))) {
				s++;
				p++;
			} else if (star) {
				p = star;
				s = ++next;
			} else
				break;
		}
		while (p < end && *p == '*')
			p++;
		if (!*s && p == end)
			return 1;
		spec = end + 1;
	} while (*end);
	return 0;
}
static W BOOL PathMatchSpecW(const wc *s, const wc *p) { return match_spec(s, p); }

/* The shell uses 240 units for a full turn and for white or full saturation. */
static W void
ColorRGBToHLS(u32 color, u16 *h, u16 *l, u16 *s)
{
	int r = color & 255, g = color >> 8 & 255, b = color >> 16 & 255;
	int hi = MAX(MAX(r, g), b), lo = MIN(MIN(r, g), b);
	int sum = hi + lo, d = hi - lo;
	double hue;

	*l = (sum * 120 + 127) / 255;
	if (!d) {
		*h = 160;
		*s = 0;
		return;
	}
	*s = 240.0 * d / MIN(sum, 510 - sum) + 0.5;
	hue = hi == r ? 40.0 * (g - b) / d : hi == g ?
	    80 + 40.0 * (b - r) / d : 160 + 40.0 * (r - g) / d;
	*h = (hue < 0 ? hue + 240 : hue) + 0.5;
}

static u32
channel(int h, double lo, double hi)
{
	double t;

	h = (h + 240) % 240;
	t = h < 40 ? h / 40.0 : h < 120 ? 1 : h < 160 ? (160 - h) / 40.0 : 0;
	return 255 * (lo + (hi - lo) * t) + 0.5;
}

static W u32
ColorHLSToRGB(u16 h, u16 l, u16 s)
{
	double mid = MIN(l, 240) / 240.0;
	double delta = MIN(mid, 1 - mid) * MIN(s, 240) / 240.0;

	return channel(h + 80, mid - delta, mid + delta) |
	    channel(h, mid - delta, mid + delta) << 8 |
	    channel(h - 80, mid - delta, mid + delta) << 16;
}

static W BOOL
PathCanonicalizeW(wc *out, const wc *path)
{
	wc tmp[261];
	const wc *p, *end;
	int pos = 0, floor, unc, parts = 0;

	if (!out || !path || len16(path) >= 260)
		return fail(ERROR_INVALID_PARAMETER);
	p = path;
	unc = PathIsNetworkPathW(path);
	if (p[0] && p[1] == ':') {
		tmp[pos++] = *p++;
		tmp[pos++] = *p++;
	}
	if (*p == '\\')
		tmp[pos++] = *p++;
	if (unc)
		tmp[pos++] = *p++;
	floor = pos;
	while (*p) {
		for (end = p; *end && *end != '\\'; end++)
			continue;
		if (end - p == 2 && *p == '.' && p[1] == '.') {
			while (pos > floor && tmp[pos-1] != '\\')
				pos--;
			if (pos > floor)
				pos--;
		} else if (end != p && !(end - p == 1 && *p == '.')) {
			if (pos && tmp[pos-1] != '\\' && tmp[pos-1] != ':')
				tmp[pos++] = '\\';
			while (p != end)
				tmp[pos++] = *p++;
			if (unc && ++parts <= 2)
				floor = pos;
		}
		p = *end ? end + 1 : end;
	}
	if (!pos || (pos == 2 && tmp[1] == ':') ||
	    (p > path && p[-1] == '\\' && tmp[pos-1] != '\\'))
		tmp[pos++] = '\\';
	if (pos >= 260)
		return fail(ERROR_INSUFFICIENT_BUFFER);
	tmp[pos] = 0;
	memcpy(out, tmp, (pos + 1) * 2);
	return 1;
}

/* There is no Windows shell file association database. */
static W u32
AssocQueryStringW(u32 flags, u32 which, const wc *assoc, const wc *extra,
    wc *out, u32 *size)
{
	if (!assoc || !size || !which)
		return 0x80070057;
	return 0x80070483;	/* ERROR_NO_ASSOCIATION */
}

static W wc *
PathCombineW(wc *out, const wc *dir, const wc *name)
{
	wc tmp[260];
	size_t n = dir ? len16(dir) : 0;

	if (!out || (!dir && !name))
		return NULL;
	if (!name)
		name = u"";
	if (!n || PathIsNetworkPathW(name) || (*name && name[1] == ':'))
		return PathCanonicalizeW(out, name) ? out : NULL;
	if (*name == '\\' && dir[1] == ':')
		n = 2;
	if (n >= NELEM(tmp))
		return NULL;
	memcpy(tmp, dir, n * 2);
	if (tmp[n-1] != '\\' && *name && *name != '\\')
		tmp[n++] = '\\';
	if (n + len16(name) >= NELEM(tmp))
		return NULL;
	memcpy(tmp + n, name, (len16(name) + 1) * 2);
	return PathCanonicalizeW(out, tmp) ? out : NULL;
}

static W BOOL
PathAppendW(wc *path, const wc *name)
{
	if (!name || !path)
		return 0;
	if (!PathIsNetworkPathW(name))
		while (*name == '\\')
			name++;
	return PathCombineW(path, path, name) != NULL;
}

static W int
PathGetDriveNumberW(const wc *s)
{
	wc c = s && *s && s[1] == ':' ? upper16(*s) : 0;
	return c >= 'A' && c <= 'Z' ? c - 'A' : -1;
}

const struct export shlwapi_exports[] = {
	F(AssocQueryStringW), F(PathCombineW), F(PathAppendW), F(PathGetDriveNumberW),
	F(PathCanonicalizeW),
	F(PathFindFileNameW), F(PathRemoveFileSpecW), F(PathFindExtensionW),
	F(PathRemoveExtensionW), F(PathFileExistsW), F(PathIsNetworkPathW),
	F(PathMatchSpecW), F(ColorRGBToHLS), F(ColorHLSToRGB), END
};
