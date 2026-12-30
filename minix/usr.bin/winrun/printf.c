/*
 * The C run-time's printf and scanf formats.  A Windows va_list is a row of
 * 8-byte slots, a long has 32 bits, and %s in a wide format is a wide string:
 * so the format is taken apart here and libc gets one conversion at a time.
 */
#include "winrun.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SLOT(ap)	(*(u64 *)((ap += 8) - 8))

/* Length of an integer argument: in bytes, 0 for the default. */
static const char *
length(const char *f, int *size)
{
	*size = 0;
	for (;; f++)
		switch (*f) {
		case 'h': *size = *size == 2 ? 1 : 2; break;
		case 'l': *size = *size == 4 ? 8 : 4; break;
		case 'j': case 'z': case 't': *size = 8; break;
		case 'w': *size = 4; break;
		case 'L': *size = 8; break;
		case 'I':
			if (f[1] == '6' && f[2] == '4') *size = 8, f += 2;
			else if (f[1] == '3' && f[2] == '2') *size = 4, f += 2;
			else *size = 8;
			break;
		default: return f;
		}
}

static void
pad(void (*put)(void *, const char *, size_t), void *to, int n)
{
	while (n-- > 0)
		put(to, " ", 1);
}

/* Returns the number of bytes; put gets them in pieces. */
int
format(void (*put)(void *, const char *, size_t), void *to, const char *f,
    ms_va ap, int wide)
{
	int total = 0;

	while (*f) {
		char spec[32], small[512], *big = NULL, *out = small, *w8 = NULL;
		int width = -1, precision = -1, size, left = 0, n, k = 1;
		const char *start = f;
		const wc *ws;
		const char *s;
		u64 v;
		double d;
		wc c16;

		n = strcspn(f, "%");
		if (n > 0) {
			put(to, f, n);
			total += n;
			f += n;
			continue;
		}
		f++;
		spec[0] = '%';
		while (*f && strchr("-+ #0", *f) != NULL) {
			if (*f == '-')
				left = 1;
			if (k < 8)
				spec[k++] = *f;
			f++;
		}
		if (*f == '*') {
			width = (int)SLOT(ap);
			f++;
			if (width < 0) {
				width = -width;
				left = 1;
				spec[k++] = '-';
			}
		} else if (*f >= '0' && *f <= '9')
			width = strtol(f, __UNCONST(&f), 10);
		if (*f == '.') {
			f++;
			if (*f == '*') {
				precision = (int)SLOT(ap);
				f++;
			} else
				precision = strtol(f, __UNCONST(&f), 10);
		}
		f = length(f, &size);
		if (*f == '\0')
			break;

		switch (*f++) {
		case 'd': case 'i':
			v = SLOT(ap);
			v = size == 8 ? v : size == 2 ? (u64)(int16_t)v :
			    size == 1 ? (u64)(int8_t)v : (u64)(i64)(int)v;
			strcpy(spec + k, "*.*lld");
			goto integer;
		case 'u': case 'o': case 'x': case 'X':
			v = SLOT(ap);
			v = size == 8 ? v : size == 2 ? (u16)v :
			    size == 1 ? (u8)v : (u32)v;
			strcpy(spec + k, "*.*llu");
			spec[k + 5] = f[-1];
		integer:
			/* A negative precision is as good as none. */
			n = asprintf(&big, spec, width < 0 ? 0 : width,
			    precision, v);
			out = big;
			break;
		case 'p':
			n = snprintf(small, sizeof(small), "%*s%016llX",
			    width > 16 && !left ? width - 16 : 0, "",
			    (unsigned long long)SLOT(ap));
			if (left && width > n)
				n += snprintf(small + n, sizeof(small) - n,
				    "%*s", width - n < 400 ? width - n : 400, "");
			break;
		case 'e': case 'E': case 'f': case 'F': case 'g': case 'G':
		case 'a': case 'A':
			v = SLOT(ap);
			memcpy(&d, &v, 8);
			strcpy(spec + k, "*.*f");
			spec[k + 3] = f[-1];
			n = asprintf(&big, spec, width < 0 ? 0 : width,
			    precision, d);
			out = big;
			break;
		case 'c': case 'C':
			v = SLOT(ap);
			if ((size == 4 || (wide != (f[-1] == 'C'))) &&
			    size != 2) {
				c16 = v;
				n = to8(&c16, 1, small, sizeof(small));
			} else
				small[0] = v, n = 1;
			goto text;
		case 's': case 'S': case 'Z':
			v = SLOT(ap);
			if (f[-1] == 'Z') {	/* a counted string */
				out = v != 0 ? FIELD(char *, v, 8) : small;
				n = v != 0 ? FIELD(u16, v, 0) : 0;
			} else if (v == 0) {
				s = "(null)";
				out = __UNCONST(s);
				n = precision >= 0 && precision < 6 ?
				    precision : 6;
			} else if ((size == 4 || (wide != (f[-1] == 'S'))) &&
			    size != 2) {
				ws = (const wc *)v;
				for (n = 0; (precision < 0 || n < precision) &&
				    ws[n]; n++)
					;
				k = to8(ws, n, NULL, 0);
				if ((out = w8 = malloc(k + 1)) == NULL)
					die("out of memory");
				n = to8(ws, n, w8, k);
			} else {
				out = (char *)v;
				n = precision >= 0 ? strnlen(out, precision) :
				    strlen(out);
			}
		text:
			if (width > n && !left)
				pad(put, to, width - n);
			put(to, out, n);
			if (width > n && left)
				pad(put, to, width - n);
			total += width > n ? width : n;
			free(w8);
			continue;
		case 'n':		/* off in Windows too */
			(void)SLOT(ap);
			continue;
		case '%':
			small[0] = '%';
			n = 1;
			break;
		default:		/* not a conversion: as it stands */
			out = __UNCONST(start);
			n = f - start;
		}
		if (n < 0)
			die("out of memory");
		put(to, out, n);
		total += n;
		free(big);
	}
	return total;
}

struct buffer {
	char *p;
	size_t room, used;
};

static void
put_buffer(void *to, const char *s, size_t n)
{
	struct buffer *b = to;

	if (b->used < b->room)
		memcpy(b->p + b->used, s,
		    n < b->room - b->used ? n : b->room - b->used);
	b->used += n;
}

/* As snprintf(). */
int
format_buffer(char *p, size_t room, const char *f, ms_va ap, int wide)
{
	struct buffer b = { p, room, 0 };
	int n = format(put_buffer, &b, f, ap, wide);

	if (room > 0)
		p[(size_t)n < room ? (size_t)n : room - 1] = '\0';
	return n;
}

/* sscanf(): every argument is a pointer. */
int
scan(const char *s, const char *f, ms_va ap)
{
	const char *start = s;
	int done = 0;

	while (*f) {
		char spec[300];
		int skip = 0, size, used = -1, r, k = 1;
		void *p = NULL;
		long long v;
		double d;

		if (strchr(" \t\n\r\v\f", *f) != NULL) {
			s += strspn(s, " \t\n\r\v\f");
			f++;
			continue;
		}
		if (*f != '%' || f[1] == '%') {
			f += *f == '%';
			if (*s != *f)
				return *s == '\0' && done == 0 ? -1 : done;
			s++, f++;
			continue;
		}
		f++;
		if (*f == '*')
			skip = 1, f++;
		spec[0] = '%';
		while (*f >= '0' && *f <= '9' && k < 10)
			spec[k++] = *f++;
		f = length(f, &size);
		if (!skip)
			p = (void *)SLOT(ap);
		if (*f == 'n') {
			if (!skip)
				*(int *)p = s - start;
			f++;
			continue;
		}
		if (*s == '\0' && *f != 'c' && *f != '[')
			return done == 0 ? -1 : done;
		switch (*f) {
		case 'd': case 'i': case 'u': case 'o': case 'x': case 'X':
		case 'p':
			sprintf(spec + k, "ll%c%%n", *f == 'p' ? 'x' : *f);
			r = sscanf(s, spec, &v, &used);
			if (r != 1)
				return r < 0 && done == 0 ? -1 : done;
			if (*f == 'p')
				size = 8;
			if (!skip)
				memcpy(p, &v, size == 0 ? 4 : size);
			break;
		case 'e': case 'f': case 'g': case 'a': case 'E': case 'G':
			strcpy(spec + k, "lf%n");
			r = sscanf(s, spec, &d, &used);
			if (r != 1)
				return r < 0 && done == 0 ? -1 : done;
			if (!skip && size != 0)
				memcpy(p, &d, 8);
			else if (!skip)
				*(float *)p = d;
			break;
		case 's': case 'c': case '[':
			spec[k++] = *f;
			if (*f == '[') {
				/* A ] that comes first is one of the set. */
				if (f[1] == '^')
					spec[k++] = *++f;
				if (f[1] == ']')
					spec[k++] = *++f;
				while (*++f && *f != ']' && k < 280)
					spec[k++] = *f;
				if (*f != ']')
					return done;
				spec[k++] = ']';
			}
			strcpy(spec + k, "%n");
			if (size == 4)
				unsupported("scanf of a wide string");
			if (skip) {
				char *t = malloc(strlen(s) + 1);

				r = t != NULL ? sscanf(s, spec, t, &used) : -1;
				free(t);
			} else
				r = sscanf(s, spec, p, &used);
			if (r != 1)
				return r < 0 && done == 0 ? -1 : done;
			break;
		default:
			return done;
		}
		f++;
		if (used > 0)
			s += used;
		done += !skip;
	}
	return done;
}
