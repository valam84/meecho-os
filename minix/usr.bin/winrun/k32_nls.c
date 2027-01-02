/*
 * kernel32: text.  The "ANSI", OEM and console code pages are all UTF-8, as
 * a program on Windows can ask for in its manifest.  There is one locale.
 */
#include "winrun.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* 0: not a page we know; 1: UTF-8; 2: ASCII and Latin-1, a byte a character. */
static int
page_kind(u32 cp)
{
	return cp <= 3 || cp == 65001 ? 1 : cp == 20127 || cp == 28591 ||
	    cp == 1252 ? 2 : 0;
}

static W int
MultiByteToWideChar(u32 cp, u32 flags, const char *s, int n, wc *d, int room)
{
	size_t len = n < 0 ? strlen(s) + 1 : (size_t)n, out, i;

	if (page_kind(cp) == 0 || n == 0)
		return fail(ERROR_INVALID_PARAMETER);
	if (page_kind(cp) == 2) {
		out = len;
		for (i = 0; i < len && i < (size_t)room; i++)
			d[i] = (u8)s[i];
	} else {
		out = to16(s, len, room > 0 ? d : NULL, room);
		if (flags & 8)			/* MB_ERR_INVALID_CHARS */
			for (i = 0; i < out && i < (size_t)room; i++)
				if (d[i] == 0xfffd)
					return fail(1113);
	}
	if (room > 0 && out > (size_t)room)
		return fail(ERROR_INSUFFICIENT_BUFFER);
	return out;
}

static W int
WideCharToMultiByte(u32 cp, u32 flags, const wc *s, int n, char *d, int room,
    const char *instead, BOOL *used)
{
	size_t len = n < 0 ? len16(s) + 1 : (size_t)n, out, i;

	if (page_kind(cp) == 0 || n == 0)
		return fail(ERROR_INVALID_PARAMETER);
	if (used != NULL)
		*used = 0;
	if (page_kind(cp) == 2) {
		out = len;
		for (i = 0; i < len; i++) {
			int bad = s[i] >= (cp == 20127 ? 0x80 : 0x100);

			if (bad && used != NULL)
				*used = 1;
			if (i < (size_t)room)
				d[i] = bad ? instead != NULL ? *instead : '?' :
				    s[i];
		}
	} else
		out = to8(s, len, room > 0 ? d : NULL, room);
	if (room > 0 && out > (size_t)room)
		return fail(ERROR_INSUFFICIENT_BUFFER);
	return out;
}

static W u32 GetACP(void) { return 65001; }
static W BOOL IsValidCodePage(u32 cp) { return page_kind(cp) != 0; }
static W BOOL IsDBCSLeadByteEx(u32 cp, u8 c) { return 0; }
static W BOOL IsDBCSLeadByte(u8 c) { return 0; }

/* CPINFO: the longest character, the default one, lead byte ranges. */
static W BOOL
GetCPInfo(u32 cp, u8 *info)
{
	if (page_kind(cp) == 0)
		return fail(ERROR_INVALID_PARAMETER);
	memset(info, 0, 20);
	FIELD(u32, info, 0) = page_kind(cp) == 1 ? 4 : 1;
	info[4] = '?';
	return 1;
}

/* CT_CTYPE1 */
static u16
type_of(wc c)
{
	u16 t = 0;

	if (c < 0x80) {
		if (c >= 'A' && c <= 'Z') t |= 1;
		if (c >= 'a' && c <= 'z') t |= 2;
		if (c >= '0' && c <= '9') t |= 4;
		if (c == ' ' || (c >= 9 && c <= 13)) t |= 8;
		if (c < 32 || c == 127) t |= 0x20;
		if (c == ' ' || c == 9) t |= 0x40;
		if ((c >= '0' && c <= '9') || ((c | 32) >= 'a' &&
		    (c | 32) <= 'f')) t |= 0x80;
		if (t & 3) t |= 0x100;
		if (t == 0) t = 0x10;
		return t | 0x200;
	}
	if (upper16(c) != c) return 0x302;
	if (lower16(c) != c) return 0x301;
	return c >= 0xc0 ? 0x300 : 0x210;
}

static W BOOL
GetStringTypeW(u32 what, const wc *s, int n, u16 *out)
{
	int i;

	if (n < 0)
		n = len16(s) + 1;
	for (i = 0; i < n; i++)
		out[i] = what == 1 ? type_of(s[i]) : 0;
	return 1;
}

static W BOOL
GetStringTypeExW(u32 locale, u32 what, const wc *s, int n, u16 *out)
{
	if (what != 1 || !s || !out || !n)
		return fail(ERROR_INVALID_PARAMETER);
	return GetStringTypeW(what, s, n, out);
}

static W int
LCMapStringW(u32 locale, u32 flags, const wc *s, int n, wc *d, int room)
{
	int i;

	if (n < 0)
		n = len16(s) + 1;
	if (flags & 0x400) {
		/* Match CompareStringW's ordinal order. Three nonzero base-255
		 * digits per UTF-16 code unit, then a single zero byte. */
		u8 *p = (u8 *)d;
		int size;

		if (n && !s[n-1])
			n--;
		if (n > 0x2aaaaaaa || room < 0 || (room && (!d || d == s)))
			return fail(ERROR_INVALID_PARAMETER);
		size = 3 * n + 1;
		if (!room)
			return size;
		if (room < size)
			return fail(ERROR_INSUFFICIENT_BUFFER);
		for (i = 0; i < n; i++) {
			u32 c = flags & 1 ? upper16(s[i]) : s[i];
			*p++ = 1 + c / (255 * 255);
			*p++ = 1 + c / 255 % 255;
			*p++ = 1 + c % 255;
		}
		*p = 0;
		return size;
	}
	if (room == 0)
		return n;
	if (n > room)
		return fail(ERROR_INSUFFICIENT_BUFFER);
	for (i = 0; i < n; i++)
		d[i] = flags & 0x200 ? upper16(s[i]) :
		    flags & 0x100 ? lower16(s[i]) : s[i];
	return n;
}

static W int
LCMapStringEx(const wc *locale, u32 flags, const wc *s, int n, wc *d,
    int room, void *v, void *r, i64 h)
{
	return LCMapStringW(0, flags, s, n, d, room);
}

/* 1 less, 2 equal, 3 greater */
static W int
CompareStringOrdinal(const wc *a, int n, const wc *b, int m, BOOL fold)
{
	int i;

	if (n < 0)
		n = len16(a);
	if (m < 0)
		m = len16(b);
	for (i = 0; i < n && i < m; i++) {
		wc x = fold ? upper16(a[i]) : a[i];
		wc y = fold ? upper16(b[i]) : b[i];

		if (x != y)
			return x < y ? 1 : 3;
	}
	return n < m ? 1 : n > m ? 3 : 2;
}
static W int CompareStringW(u32 loc, u32 flags, const wc *a, int n, const wc *b, int m)
{ return CompareStringOrdinal(a, n, b, m, flags & 1); }
static W int CompareStringEx(const wc *loc, u32 flags, const wc *a, int n,
    const wc *b, int m, void *v, void *r, i64 p)
{ return CompareStringOrdinal(a, n, b, m, flags & 1); }

static W u32 GetUserDefaultLCID(void) { return 0x409; }
static W u16 GetUserDefaultLangID(void) { return 0x409; }
static W BOOL IsValidLocale(u32 l, u32 f) { return l == 0x409 || l == 0x7f; }
static W BOOL EnumSystemLocalesW(W BOOL (*f)(wc *), u32 flags)
{ wc us[] = { '0','0','0','0','0','4','0','9', 0 }; f(us); return 1; }

static W int
GetLocaleInfoW(u32 loc, u32 what, wc *buf, int room)
{
	const char *s;
	size_t n;

	if (room < 0 || (!buf && room))
		return fail(ERROR_INVALID_PARAMETER);
	switch (what & 0xffff) {
	case 1: s = "0409"; break;
	case 3: s = "ENU"; break;
	case 0x0c: s = ","; break;
	case 0x14: s = "$"; break;
	case 0x1d: s = "/"; break;
	case 0x1e: s = ":"; break;
	case 0x1f: s = "M/d/yyyy"; break;
	case 0x20: s = "dddd, MMMM d, yyyy"; break;
	case 0x28: s = "AM"; break;
	case 0x29: s = "PM"; break;
	case 0x1003: s = "h:mm:ss tt"; break;
	case 0x0e: s = "."; break;		/* LOCALE_SDECIMAL */
	case 0x0f: s = ","; break;		/* LOCALE_STHOUSAND */
	case 0x59: s = "en"; break;		/* LOCALE_SISO639LANGNAME */
	case 0x5a: s = "US"; break;		/* LOCALE_SISO3166CTRYNAME */
	case 0x5c: s = "en-US"; break;		/* LOCALE_SNAME */
	case 0x1001: case 0x02: s = "English"; break;
	case 0x1002: case 0x06: s = "United States"; break;
	case 0x1004: case 0x0b:			/* the code pages */
		if (what & 0x20000000) {
			if (room == 1)
				return fail(ERROR_INSUFFICIENT_BUFFER);
			if (room >= 2) {
				buf[0] = 65001;
				buf[1] = 0;
			}
			return 2;
		}
		s = "65001";
		break;
	default:
		return fail(ERROR_INVALID_PARAMETER);
	}
	n = to16(s, strlen(s) + 1, buf, room);
	return room == 0 || n <= (size_t)room ? (int)n :
	    fail(ERROR_INSUFFICIENT_BUFFER);
}

static __thread u32 locale = 0x409;
static W u32 GetThreadLocale(void) { return locale; }

static W BOOL
SetThreadLocale(u32 id)
{
	if (id == 0x400 || id == 0x800)
		id = 0x409;
	if (!IsValidLocale(id, 0))
		return fail(ERROR_INVALID_PARAMETER);
	locale = id;
	return 1;
}

static W u16
SetThreadUILanguage(u16 id)
{
	/* English is the only installed UI language. */
	return id == 0 || id == 0x409 ? 0x409 : fail(ERROR_INVALID_PARAMETER);
}

static W int
LCIDToLocaleName(u32 id, wc *out, int room, u32 flags)
{
	const wc *s = id == 0x7f ? u"" : u"en-US";
	int n = len16(s) + 1;

	if (!IsValidLocale(id, 0) && id != 0x400 && id != 0x800)
		return fail(ERROR_INVALID_PARAMETER);
	if (room < 0 || (!out && room))
		return fail(ERROR_INVALID_PARAMETER);
	if (room && room < n)
		return fail(ERROR_INSUFFICIENT_BUFFER);
	if (room)
		memcpy(out, s, n * 2);
	return n;
}

static W u32
LocaleNameToLCID(const wc *name, u32 flags)
{
	if (!name || !cmpi16(name, u"en-US") || !cmpi16(name, u"!x-sys-default-locale"))
		return 0x409;
	if (!*name)
		return 0x7f;
	if (!cmpi16(name, u"en"))
		return flags & 0x08000000 ? 9 : 0x409;
	return fail(ERROR_INVALID_PARAMETER);
}

static W int
GetLocaleInfoEx(const wc *name, u32 what, wc *buf, int room)
{
	u32 id = LocaleNameToLCID(name, 0);
	return id ? GetLocaleInfoW(id, what, buf, room) : 0;
}

static W int
GetLocaleInfoA(u32 id, u32 what, char *buf, int room)
{
	wc tmp[128];
	int n;

	if (room < 0 || (!buf && room))
		return fail(ERROR_INVALID_PARAMETER);
	n = GetLocaleInfoW(id, what, tmp, NELEM(tmp));
	if (!n)
		return 0;
	if (what & 0x20000000) {
		if (room && room < 4)
			return fail(ERROR_INSUFFICIENT_BUFFER);
		if (room)
			memcpy(buf, tmp, 4);
		return 4;
	}
	n = to8(tmp, n, buf, room);
	return !room || n <= room ? n : fail(ERROR_INSUFFICIENT_BUFFER);
}

static const struct { u32 code; const char *name; } pages[] = {
	{ 1252, "Western European (Windows)" }, { 20127, "US-ASCII" },
	{ 28591, "Western European (ISO)" }, { 65001, "Unicode (UTF-8)" }
};

static W BOOL
EnumSystemCodePagesW(W BOOL (*visit)(wc *), u32 flags)
{
	char s[16];
	wc name[16];
	size_t i;

	if (!visit || (flags != 1 && flags != 2))
		return fail(ERROR_INVALID_PARAMETER);
	for (i = 0; i < NELEM(pages); i++) {
		snprintf(s, sizeof(s), "%u", pages[i].code);
		to16(s, strlen(s) + 1, name, NELEM(name));
		if (!visit(name))
			break;
	}
	return 1;
}

static W BOOL
GetCPInfoExW(u32 cp, u32 flags, u8 *info)
{
	size_t i;
	char name[96];

	if (!info || flags || !page_kind(cp))
		return fail(ERROR_INVALID_PARAMETER);
	if (cp <= 3)
		cp = 65001;
	for (i = 0; i < NELEM(pages); i++) {
		if (cp != pages[i].code)
			continue;
		GetCPInfo(cp, info);
		FIELD(wc, info, 18) = cp == 65001 ? 0xfffd : '?';
		FIELD(u32, info, 20) = cp;
		snprintf(name, sizeof(name), "%u  (%s)", cp, pages[i].name);
		to16(name, strlen(name) + 1, (wc *)(info + 24), 260);
		return 1;
	}
	return fail(ERROR_INVALID_PARAMETER);
}

static W int
MulDiv(int n, int by, int div)
{
	i64 p = (i64)n * by, d = div, result;

	if (!div)
		return -1;
	result = (llabs(p) + llabs(d) / 2) / llabs(d);
	if ((p < 0) != (d < 0))
		result = -result;
	return result < -2147483647 || result > 2147483647 ? -1 : (int)result;
}

/*
 * FormatMessage: %1 to %99 take strings, %1!d! a printf format; %% %n %. and
 * the like stand for themselves.  Messages come from our table or the call;
 * those a program keeps in its resources are not looked up yet.
 */
static char *
format_message(u32 flags, const char *source, u32 id, u64 *args)
{
	const char *t = NULL;
	char *out = strdup(""), *more, piece[512];

	if (flags & 0x400)
		t = source;
	else if (flags & 0x1000)
		t = error_text(id & 0xffff0000 ? id & 0xffff : id);
	if (t == NULL) {
		free(out);
		fail(317);			/* ERROR_MR_MID_NOT_FOUND */
		return NULL;
	}
	while (*t) {
		piece[0] = *t++;
		piece[1] = '\0';
		if (piece[0] == '%' && *t >= '1' && *t <= '9' &&
		    !(flags & 0x200) && args != NULL) {
			int k = strtol(t, __UNCONST(&t), 10);
			char fmt[32] = "%s";

			if (*t == '!' && strcspn(t + 1, "!") < 30) {
				size_t n = strcspn(t + 1, "!");

				fmt[0] = '%';
				memcpy(fmt + 1, t + 1, n);
				fmt[n + 1] = '\0';
				t += n + (t[n + 1] == '!' ? 2 : 1);
			}
			if (!(flags & 0x2000)) {
				/* va_list *: the list, not its start */
				format_buffer(piece, sizeof(piece), fmt,
				    *(ms_va *)args + 8 * (k - 1), flags >> 31);
			} else
				format_buffer(piece, sizeof(piece), fmt,
				    (ms_va)(args + k - 1), flags >> 31);
		} else if (piece[0] == '%' && *t && !(flags & 0x200) &&
		    strchr("%.! nrtb", *t) != NULL)
			switch (*t++) {
			case 'n': strcpy(piece, "\r\n"); break;
			case 'r': piece[0] = '\r'; break;
			case 't': piece[0] = '\t'; break;
			default: piece[0] = t[-1];
			}
		if (asprintf(&more, "%s%s", out, piece) < 0)
			die("out of memory");
		free(out);
		out = more;
	}
	if (flags & 0x1000 && !(flags & 0x400)) {
		if (asprintf(&more, "%s\r\n", out) < 0)
			die("out of memory");
		free(out);
		out = more;
	}
	return out;
}

static W u32
FormatMessageA(u32 flags, const char *source, u32 id, u32 lang, char *buf,
    u32 room, u64 *args)
{
	char *s = format_message(flags, source, id, args);
	u32 n;

	if (s == NULL)
		return 0;
	n = strlen(s);
	if (flags & 0x100) {
		*(char **)buf = w_alloc(n + 1 > room ? n + 1 : room, 0);
		buf = *(char **)buf;
	} else if (n + 1 > room) {
		free(s);
		return fail(ERROR_INSUFFICIENT_BUFFER);
	}
	memcpy(buf, s, n + 1);
	free(s);
	return n;
}

static W u32
FormatMessageW(u32 flags, const wc *source, u32 id, u32 lang, wc *buf,
    u32 room, u64 *args)
{
	char *src = flags & 0x400 ? dup8(source) : NULL, *s;
	u32 n;

	/* %s means a wide string in this one. */
	s = format_message(flags | 0x80000000, src, id, args);
	free(src);
	if (s == NULL)
		return 0;
	n = to16(s, strlen(s) + 1, NULL, 0);
	if (flags & 0x100) {
		*(wc **)buf = w_alloc((n > room ? n : room) * 2, 0);
		buf = *(wc **)buf;
	} else if (n > room) {
		free(s);
		return fail(ERROR_INSUFFICIENT_BUFFER);
	}
	to16(s, strlen(s) + 1, buf, n);
	free(s);
	return n - 1;
}

static W int lstrlenA(const char *s) { return s != NULL ? strlen(s) : 0; }
static W int lstrlenW(const wc *s) { return s != NULL ? len16(s) : 0; }
static W int lstrcmpA(const char *a, const char *b) { return strcmp(a, b); }
static W int lstrcmpiA(const char *a, const char *b)
{ return strcasecmp(a, b); }

static W int
lstrcmpW(const wc *a, const wc *b)
{
	while (*a == *b && *a != 0)
		a++, b++;
	return *a < *b ? -1 : *a > *b;
}

static W wc *
lstrcpyW(wc *d, const wc *s)
{
	return memmove(d, s, (len16(s) + 1) * 2);
}
static W char *lstrcpyA(char *d, const char *s) { return strcpy(d, s); }
static W char *lstrcatA(char *d, const char *s) { return strcat(d, s); }
static W wc *lstrcatW(wc *d, const wc *s)
{ lstrcpyW(d + len16(d), s); return d; }

/* The copies with a limit always end in a zero. */
static W char *
lstrcpynA(char *d, const char *s, int room)
{
	if (room > 0)
		strlcpy(d, s, room);
	return d;
}

static W wc *
lstrcpynW(wc *d, const wc *s, int room)
{
	int i;

	for (i = 0; i + 1 < room && s[i] != 0; i++)
		d[i] = s[i];
	if (room > 0)
		d[i] = 0;
	return d;
}
static W int lstrcmpiW(const wc *a, const wc *b)
{ int r = cmpi16(a, b); return r < 0 ? -1 : r > 0; }

const struct export nls_exports[] = {
	F(MultiByteToWideChar), F(WideCharToMultiByte), F(GetACP),
	{ "GetOEMCP", GetACP }, F(IsValidCodePage), F(IsDBCSLeadByteEx),
	F(IsDBCSLeadByte), F(GetCPInfo), F(GetStringTypeW), F(LCMapStringW),
	F(LCMapStringEx), F(CompareStringOrdinal), F(CompareStringW),
	F(CompareStringEx), F(GetUserDefaultLCID),
	{ "GetSystemDefaultLCID", GetUserDefaultLCID },
	F(GetThreadLocale), F(SetThreadLocale), F(SetThreadUILanguage),
	F(LCIDToLocaleName), F(LocaleNameToLCID), F(GetLocaleInfoEx),
	F(GetLocaleInfoA), F(EnumSystemCodePagesW), F(GetCPInfoExW), F(MulDiv),
	F(GetUserDefaultLangID),
	F(GetStringTypeExW), { "GetUserDefaultUILanguage", GetUserDefaultLangID },
	{ "GetSystemDefaultUILanguage", GetUserDefaultLangID },
	{ "GetSystemDefaultLangID", GetUserDefaultLangID },
	F(IsValidLocale), F(EnumSystemLocalesW), F(GetLocaleInfoW),
	F(FormatMessageA), F(FormatMessageW), F(lstrlenA), F(lstrlenW),
	F(lstrcmpiW), F(lstrcmpA), F(lstrcmpiA), F(lstrcmpW), F(lstrcpyA),
	F(lstrcpyW), F(lstrcatA), F(lstrcatW), F(lstrcpynA), F(lstrcpynW),
	END
};
