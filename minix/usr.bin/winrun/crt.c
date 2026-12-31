/*
 * The C run-time: start and end, memory, strings, characters, numbers, time.
 * One locale, "C", and UTF-8 text; a long has 32 bits, a wchar_t 16.
 */
#include "winrun.h"
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

typedef W void (*vfn)(void);
typedef W int (*ifn)(void);

/* ---- start and end ---- */

static vfn *at_exit;
static int n_at_exit, room_at_exit;
static int argc_;
static char **argv_;
static wc **wargv, **wenviron;
static char **initenv;

static W int
c_atexit(vfn f)
{
	LOCKED;

	if (n_at_exit == room_at_exit) {
		room_at_exit = room_at_exit * 2 + 32;
		if ((at_exit = realloc(at_exit,
		    room_at_exit * sizeof(*at_exit))) == NULL)
			die("out of memory");
	}
	at_exit[n_at_exit++] = f;
	return 0;
}
static W vfn c_onexit(vfn f) { c_atexit(f); return f; }

void
run_atexit(void)
{
	while (n_at_exit > 0)
		at_exit[--n_at_exit]();
}

static W void c_exit(int status) { run_atexit(); leave(status); }
static W void c__exit(int status) { leave(status); }
static W void c_cexit(void) { run_atexit(); flush_all(); }
static W void c_c_exit(void) { }

static W void
c_initterm(vfn *f, vfn *end)
{
	for (; f < end; f++)
		if (*f != NULL)
			(*f)();
}

static W int
c_initterm_e(ifn *f, ifn *end)
{
	int r = 0;

	for (; r == 0 && f < end; f++)
		if (*f != NULL)
			r = (*f)();
	return r;
}

/* _onexit_table_t: first, last, end */
static W int
initialize_onexit_table(vfn **t)
{
	t[0] = t[1] = t[2] = NULL;
	return 0;
}

static W int
register_onexit_function(vfn **t, vfn f)
{
	LOCKED;
	size_t n = t[1] - t[0], room = t[2] - t[0];

	if (n == room) {
		room = room * 2 + 32;
		if ((t[0] = realloc(t[0], room * sizeof(vfn))) == NULL)
			die("out of memory");
		t[1] = t[0] + n;
		t[2] = t[0] + room;
	}
	*t[1]++ = f;
	return 0;
}

static W int
execute_onexit_table(vfn **t)
{
	while (t[1] > t[0])
		(*--t[1])();
	free(t[0]);
	return initialize_onexit_table(t);
}

/* A DLL of the old run-time keeps its own list: start, end. */
static W vfn
c_dllonexit(vfn f, vfn **start, vfn **end)
{
	size_t n = *end - *start;
	vfn *v = w_realloc(*start, (n + 1) * sizeof(vfn), 0);

	if (v == NULL)
		return NULL;
	v[n] = f;
	*start = v;
	*end = v + n + 1;
	return f;
}

static void
make_arguments(void)
{
	int i, n = 0;

	if (argv_ != NULL)
		return;
	argv_ = split_command_line(command_line, &argc_);
	wargv = calloc(argc_ + 1, sizeof(*wargv));
	for (i = 0; i < argc_; i++)
		wargv[i] = dup16(argv_[i]);
	while (win_env[n] != NULL)
		n++;
	wenviron = calloc(n + 1, sizeof(*wenviron));
	for (i = 0; i < n; i++)
		wenviron[i] = dup16(win_env[i]);
	initenv = win_env;
}

static W int
c_getmainargs(int *argc, char ***argv, char ***env, int glob, void *info)
{
	make_arguments();
	*argc = argc_;
	*argv = argv_;
	*env = win_env;
	return 0;
}

static W int
c_wgetmainargs(int *argc, wc ***argv, wc ***env, int glob, void *info)
{
	make_arguments();
	*argc = argc_;
	*argv = wargv;
	*env = wenviron;
	return 0;
}

static W int configure_argv(int mode) { make_arguments(); return 0; }
static W int *p_argc(void) { make_arguments(); return &argc_; }
static W char ***p_argv(void) { make_arguments(); return &argv_; }
static W wc ***p_wargv(void) { make_arguments(); return &wargv; }
static W char ***p_environ(void) { return &win_env; }
static W wc ***p_wenviron(void) { make_arguments(); return &wenviron; }
static W char **p_acmdln(void) { return &command_line; }
static W wc **p_wcmdln(void) { return &command_line16; }
static W char **initial_environment(void) { return win_env; }
static W wc **initial_wide_environment(void)
{ make_arguments(); return wenviron; }

static W void nothing(void) { }
static W int zero(void) { return 0; }
static W int *c_errno(void) { return &crt_errno; }
static W u32 *c_doserrno(void) { return &last_error; }
static W int set_errno(int e) { crt_errno = e; return 0; }
static W int get_errno(int *e) { *e = crt_errno; return 0; }

/* ---- the end that nobody wanted ---- */

static void (*on_signal[32]);

static W void
c_abort(void)
{
	W void (*f)(int) = on_signal[22];

	if (f != NULL && f != (void *)1)
		f(22);
	flush_all();
	leave(3);
}
static W void c_amsg_exit(int code)
{ unsupported("the run-time could not start: R60%02d", code); }
static W void c_purecall(void)
{ unsupported("a pure virtual function was called"); }

static W void
c_assert(const char *what, const char *file, u32 line)
{
	flush_all();
	fprintf(stderr, "Assertion failed: %s, file %s, line %u\n", what, file,
	    line);
	c_abort();
}

static W void
c_wassert(const wc *what, const wc *file, u32 line)
{
	c_assert(dup8(what), dup8(file), line);
}

/* Windows' numbers of the signals that have ours. */
static int
our_signal(int sig)
{
	switch (sig) {
	case 2: return SIGINT;
	case 4: return SIGILL;
	case 8: return SIGFPE;
	case 11: return SIGSEGV;
	case 15: return SIGTERM;
	default: return 0;		/* SIGBREAK 21, SIGABRT 22 */
	}
}

static void
caught(int sig)
{
	int theirs = sig == SIGINT ? 2 : sig == SIGILL ? 4 :
	    sig == SIGFPE ? 8 : sig == SIGSEGV ? 11 : 15;
	W void (*f)(int) = on_signal[theirs];

	/* It has to be set again for the next one, as in Windows. */
	on_signal[theirs] = NULL;
	if (f != NULL)
		f(theirs);
}

static W void *
c_signal(int sig, void *f)
{
	int ours = our_signal(sig);
	void *old;

	if (ours == 0 && sig != 21 && sig != 22) {
		crt_errno = 22;
		return (void *)-1;
	}
	old = on_signal[sig];
	on_signal[sig] = f;
	if (ours != 0)
		signal(ours, f == NULL ? SIG_DFL : f == (void *)1 ? SIG_IGN :
		    caught);
	return old;
}

static W int
c_raise(int sig)
{
	int ours = our_signal(sig);

	if (sig == 22)
		c_abort();
	if (ours == 0 || raise(ours) != 0)
		return -1;
	return 0;
}

/* ---- memory ---- */

static void *
or_enomem(void *p)
{
	if (p == NULL)
		crt_errno = 12;
	return p;
}
static W void *c_malloc(u64 n) { return or_enomem(w_alloc(n, 0)); }
static W void *c_calloc(u64 n, u64 size)
{
	return or_enomem(size != 0 && n > (1ULL << 40) / size ? NULL :
	    w_alloc(n * size, 1));
}
static W void *c_realloc(void *p, u64 n)
{
	if (p != NULL && n == 0) {
		w_free(p);
		return NULL;
	}
	return or_enomem(w_realloc(p, n, 0));
}
static W void c_free(void *p) { w_free(p); }
static W u64 c_msize(void *p) { return w_size(p); }

/* The aligned kind: the block's true start stands in front of it. */
static W void *
c_aligned_malloc(u64 n, u64 align)
{
	u8 *p = w_alloc(n + align + 8, 0), *q;

	if (p == NULL)
		return or_enomem(NULL);
	q = (u8 *)ROUND((u64)p + 8, align);
	((void **)q)[-1] = p;
	return q;
}
static W void c_aligned_free(void *p)
{ if (p != NULL) w_free(((void **)p)[-1]); }

/* ---- functions that are the same here ---- */

#define P1(r, name, a)							\
static W r c_##name(a x) { return name(x); }
#define P2(r, name, a, b)						\
static W r c_##name(a x, b y) { return name(x, y); }
#define P3(r, name, a, b, c)						\
static W r c_##name(a x, b y, c z) { return name(x, y, z); }

P3(void *, memcpy, void *, const void *, u64)
P3(void *, memmove, void *, const void *, u64)
P3(void *, memset, void *, int, u64)
P3(int, memcmp, const void *, const void *, u64)
P3(void *, memchr, const void *, int, u64)
P1(u64, strlen, const char *)
P2(u64, strnlen, const char *, u64)
P2(char *, strcpy, char *, const char *)
P3(char *, strncpy, char *, const char *, u64)
P2(char *, strcat, char *, const char *)
P3(char *, strncat, char *, const char *, u64)
P2(int, strcmp, const char *, const char *)
P3(int, strncmp, const char *, const char *, u64)
P2(char *, strchr, const char *, int)
P2(char *, strrchr, const char *, int)
P2(char *, strstr, const char *, const char *)
P2(char *, strpbrk, const char *, const char *)
P2(u64, strspn, const char *, const char *)
P2(u64, strcspn, const char *, const char *)
static W char *c_strtok(char *s, const char *d)
{ static __thread char *rest; return strtok_r(s, d, &rest); }
P3(char *, strtok_r, char *, const char *, char **)
P1(double, atof, const char *)
P1(int, atoi, const char *)
P1(i64, atoll, const char *)
P2(double, strtod, const char *, char **)
P2(float, strtof, const char *, char **)
P1(int, abs, int)

static W int c_stricmp(const char *a, const char *b)
{ return strcasecmp(a, b); }
static W int c_strnicmp(const char *a, const char *b, u64 n)
{ return strncasecmp(a, b, n); }

static W char *
c_strdup(const char *s)
{
	size_t n = strlen(s) + 1;
	char *d = c_malloc(n);

	return d != NULL ? memcpy(d, s, n) : NULL;
}

static W char *
c_strlwr(char *s)
{
	char *p;

	for (p = s; *p; p++)
		*p = tolower((u8)*p);
	return s;
}

static W char *
c_strupr(char *s)
{
	char *p;

	for (p = s; *p; p++)
		*p = toupper((u8)*p);
	return s;
}

static W char *
c_strrev(char *s)
{
	char *a = s, *b = s + strlen(s), t;

	while (a < --b)
		t = *a, *a++ = *b, *b = t;
	return s;
}

/* The checked ones: ERANGE and an empty string if there is no room. */
static W int
c_strncpy_s(char *d, u64 room, const char *s, u64 most)
{
	size_t n = strnlen(s, most > INT64_MAX ? INT64_MAX : most);

	if (d == NULL || room == 0)
		return 22;
	if (n >= room) {
		if (most == (u64)-1) {		/* _TRUNCATE */
			memcpy(d, s, room - 1);
			d[room - 1] = '\0';
			return 80;
		}
		d[0] = '\0';
		return crt_errno = 34;
	}
	memcpy(d, s, n);
	d[n] = '\0';
	return 0;
}
static W int c_strcpy_s(char *d, u64 room, const char *s)
{ return c_strncpy_s(d, room, s, (u64)-2 >> 1); }

static W int
c_strcat_s(char *d, u64 room, const char *s)
{
	size_t n = strnlen(d, room);

	return n == room ? 22 : c_strncpy_s(d + n, room - n, s, (u64)-2 >> 1);
}

static W int
c_memcpy_s(void *d, u64 room, const void *s, u64 n)
{
	if (n > room) {
		memset(d, 0, room);
		return crt_errno = 34;
	}
	memmove(d, s, n);
	return 0;
}

static W char *
c_strerror(int e)
{
	static __thread char buf[96];
	int i;

	/* The caller's numbers are Windows'. */
	for (i = 0; i <= ELAST; i++)
		if (i == 0 ? e == 0 : crt_errno_of(i) == e && (e != 22 ||
		    i == EINVAL))
			return strcpy(buf, i == 0 ? "No error" : strerror(i));
	return strcpy(buf, "Unknown error");
}

static W int
c_strerror_s(char *buf, u64 room, int e)
{
	return c_strncpy_s(buf, room, c_strerror(e), (u64)-1);
}

static W void
c_perror(const char *s)
{
	if (s != NULL && *s)
		fprintf(stderr, "%s: ", s);
	fprintf(stderr, "%s\n", c_strerror(crt_errno));
}

/* ---- numbers ---- */

static i64
clamp(long long v, i64 low, i64 high, int e)
{
	if (e == ERANGE || v < low || v > high) {
		crt_errno = 34;
		return v < 0 ? low : high;
	}
	return v;
}

static W int
c_strtol(const char *s, char **end, int base)
{
	errno = 0;
	return clamp(strtoll(s, end, base), INT_MIN, INT_MAX, errno);
}

static W u32
c_strtoul(const char *s, char **end, int base)
{
	unsigned long long v;

	errno = 0;
	v = strtoull(s, end, base);
	/* A minus sign is allowed: the value turns round. */
	if (errno == ERANGE || (v > UINT_MAX && -v > UINT_MAX)) {
		crt_errno = 34;
		return UINT_MAX;
	}
	return v;
}

static W i64
c_strtoll(const char *s, char **end, int base)
{
	i64 v;

	errno = 0;
	v = strtoll(s, end, base);
	if (errno == ERANGE)
		crt_errno = 34;
	return v;
}

static W u64
c_strtoull(const char *s, char **end, int base)
{
	u64 v;

	errno = 0;
	v = strtoull(s, end, base);
	if (errno == ERANGE)
		crt_errno = 34;
	return v;
}
static W int c_atol(const char *s) { return c_strtol(s, NULL, 10); }
static W i64 c_llabs(i64 v) { return v < 0 ? -v : v; }

static char *
to_text(u64 v, char *d, int base, int minus)
{
	char b[70], *p = b + sizeof(b) - 1;

	*p = '\0';
	do
		*--p = "0123456789abcdefghijklmnopqrstuvwxyz"[v % base];
	while ((v /= base) != 0);
	if (minus)
		*--p = '-';
	return strcpy(d, p);
}
static W char *c_itoa(int v, char *d, int base)
{ return base == 10 && v < 0 ? to_text(-(i64)v, d, 10, 1) :
    to_text((u32)v, d, base, 0); }
static W char *c_i64toa(i64 v, char *d, int base)
{ return base == 10 && v < 0 ? to_text(-(u64)v, d, 10, 1) :
    to_text(v, d, base, 0); }
static W char *c_ultoa(u32 v, char *d, int base)
{ return to_text(v, d, base, 0); }
static W char *c_ui64toa(u64 v, char *d, int base)
{ return to_text(v, d, base, 0); }

/* The generator every Microsoft C has had: programs know its numbers. */
static __thread u32 seed = 1;
static W void c_srand(u32 s) { seed = s; }
static W int c_rand(void)
{ seed = seed * 214013 + 2531011; return seed >> 16 & 0x7fff; }
static W int c_rand_s(u32 *v) { *v = arc4random(); return 0; }

typedef W int (*compare)(const void *, const void *);
static __thread compare order;
static int by_order(const void *a, const void *b) { return order(a, b); }

static W void
c_qsort(void *base, u64 n, u64 size, compare f)
{
	compare outer = order;		/* f may sort something itself */

	order = f;
	qsort(base, n, size, by_order);
	order = outer;
}

static W void *
c_bsearch(const void *key, const void *base, u64 n, u64 size, compare f)
{
	const u8 *p = base;

	while (n > 0) {
		const u8 *m = p + n / 2 * size;
		int r = f(key, m);

		if (r == 0)
			return __UNCONST(m);
		if (r > 0) {
			p = m + size;
			n -= n / 2 + 1;
		} else
			n /= 2;
	}
	return NULL;
}

/* ---- characters ---- */

/* The table's bits: upper, lower, digit, space, punct, cntrl, blank, hex. */
static u16 type_table[257];

static u16
bits_of(int c)
{
	u16 t = 0;

	if (c < 0 || c > 127)
		return 0;
	if (isupper(c)) t |= 0x101;
	if (islower(c)) t |= 0x102;
	if (isdigit(c)) t |= 4;
	if (isspace(c)) t |= 8;
	if (ispunct(c)) t |= 0x10;
	if (iscntrl(c)) t |= 0x20;
	if (c == ' ') t |= 0x40;
	if (isxdigit(c)) t |= 0x80;
	return t;
}

static W const u16 *
c_pctype_func(void)
{
	int i;

	if (type_table['0' + 1] == 0)
		for (i = 0; i < 256; i++)
			type_table[i + 1] = bits_of(i);
	return type_table + 1;
}
static const u16 *type_pointer(void) { return c_pctype_func(); }

static u16
wide_bits(wc c)
{
	return c < 128 ? bits_of(c) : upper16(c) != c ? 0x102 :
	    lower16(c) != c ? 0x101 : 0;
}

#define IS(name, bits)							\
static W int c_is##name(int c) { return type_pointer()[c & 0xff] & (bits); } \
static W int c_isw##name(wc c) { return wide_bits(c) & (bits); }
IS(upper, 1) IS(lower, 2) IS(digit, 4) IS(space, 8) IS(punct, 0x10)
IS(cntrl, 0x20) IS(xdigit, 0x80) IS(alpha, 0x100) IS(alnum, 0x104)
IS(graph, 0x114) IS(print, 0x154)

static W int c_isctype(int c, int bits)
{ return type_pointer()[c & 0xff] & bits; }
static W int c_iswctype(wc c, u16 bits) { return wide_bits(c) & bits; }
static W int c_tolower(int c)
{ return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static W int c_toupper(int c)
{ return c >= 'a' && c <= 'z' ? c - 32 : c; }
static W wc c_towlower(wc c) { return lower16(c); }
static W wc c_towupper(wc c) { return upper16(c); }

/* ---- wide strings ---- */

static W u64 c_wcslen(const wc *s) { return len16(s); }

static W u64
c_wcsnlen(const wc *s, u64 most)
{
	u64 n = 0;

	while (n < most && s[n])
		n++;
	return n;
}

static W wc *
c_wcsncpy(wc *d, const wc *s, u64 n)
{
	u64 i;

	for (i = 0; i < n && s[i]; i++)
		d[i] = s[i];
	for (; i < n; i++)
		d[i] = 0;
	return d;
}
static W wc *c_wcscpy(wc *d, const wc *s)
{ return memmove(d, s, (len16(s) + 1) * 2); }
static W wc *c_wcscat(wc *d, const wc *s)
{ c_wcscpy(d + len16(d), s); return d; }

static W int
c_wcsncmp(const wc *a, const wc *b, u64 n)
{
	for (; n > 0; n--, a++, b++)
		if (*a != *b || *a == 0)
			return *a < *b ? -1 : *a > *b;
	return 0;
}
static W int c_wcscmp(const wc *a, const wc *b)
{ return c_wcsncmp(a, b, (u64)-1); }
static W int c_wcsicmp(const wc *a, const wc *b) { return cmpi16(a, b); }

static W int
c_wcsnicmp(const wc *a, const wc *b, u64 n)
{
	for (; n > 0; n--, a++, b++)
		if (upper16(*a) != upper16(*b) || *a == 0)
			return (int)upper16(*a) - (int)upper16(*b);
	return 0;
}

static W wc *
c_wcschr(const wc *s, wc c)
{
	for (; ; s++) {
		if (*s == c)
			return __UNCONST(s);
		if (*s == 0)
			return NULL;
	}
}

static W wc *
c_wcsrchr(const wc *s, wc c)
{
	const wc *r = NULL;

	do
		if (*s == c)
			r = s;
	while (*s++);
	return __UNCONST(r);
}

static W wc *
c_wcsstr(const wc *s, const wc *what)
{
	size_t n = len16(what);

	for (; ; s++) {
		if (c_wcsncmp(s, what, n) == 0)
			return __UNCONST(s);
		if (*s == 0)
			return NULL;
	}
}

static W wc *
c_wcspbrk(const wc *s, const wc *set)
{
	for (; *s; s++)
		if (c_wcschr(set, *s) != NULL)
			return __UNCONST(s);
	return NULL;
}

static W wc *
c_wcsdup(const wc *s)
{
	size_t n = (len16(s) + 1) * 2;
	wc *d = c_malloc(n);

	return d != NULL ? memcpy(d, s, n) : NULL;
}

/* A number's digits are ASCII, so the UTF-8 length is the UTF-16 one. */
static W int
c_wcstol(const wc *s, wc **end, int base)
{
	char *n = dup8(s), *e;
	int v = c_strtol(n, &e, base);

	if (end != NULL)
		*end = (wc *)__UNCONST(s) + (e - n);
	free(n);
	return v;
}

static W u32
c_wcstoul(const wc *s, wc **end, int base)
{
	char *n = dup8(s), *e;
	u32 v = c_strtoul(n, &e, base);

	if (end != NULL)
		*end = (wc *)__UNCONST(s) + (e - n);
	free(n);
	return v;
}
static W int c_wtoi(const wc *s) { return c_wcstol(s, NULL, 10); }

/*
 * Multibyte characters.  A wchar_t holds one UTF-16 unit, and there is no
 * state to keep the second half of a pair in: what needs two is a U+FFFD.
 */
static W u64
c_mbrtowc(wc *d, const char *s, u64 n, void *state)
{
	u8 c;
	wc out[2];
	size_t k;

	if (s == NULL)
		return 0;
	if (n == 0)
		return (u64)-2;
	c = *s;
	k = c < 0x80 ? 1 : c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc2 ? 2 : 0;
	if (k == 0) {
		crt_errno = 42;
		return (u64)-1;
	}
	if (k > n)
		return (u64)-2;
	if (to16(s, k, out, 2) != 1)
		out[0] = 0xfffd;
	if (d != NULL)
		*d = out[0];
	return c == 0 ? 0 : k;
}
static W int c_mblen(const char *s, u64 n)
{ return s == NULL ? 0 : (int)c_mbrtowc(NULL, s, n, NULL); }
static W int c_mbtowc(wc *d, const char *s, u64 n)
{ return s == NULL ? 0 : (int)c_mbrtowc(d, s, n, NULL); }

static W u64
c_wcrtomb(char *d, wc c, void *state)
{
	return d == NULL ? 1 : to8(&c, 1, d, 4);
}

static W u64
c_mbstowcs(wc *d, const char *s, u64 room)
{
	size_t n = to16(s, strlen(s) + 1, d, d != NULL ? room : 0);

	return d != NULL && n > room ? room : n - 1;
}

static W u64
c_wcstombs(char *d, const wc *s, u64 room)
{
	size_t n = to8(s, len16(s) + 1, d, d != NULL ? room : 0);

	return d != NULL && n > room ? room : n - 1;
}

/* ---- the locale ---- */

static W char *
c_setlocale(int what, const char *name)
{
	static char c[] = "C";

	return name == NULL || *name == '\0' || strcmp(name, "C") == 0 ||
	    strcmp(name, "POSIX") == 0 ? c : NULL;
}

static W void *
c_localeconv(void)
{
	/* Ten strings, 14 chars, eight wide strings. */
	static struct {
		const char *s[10];
		char c[16];
		const wc *w[8];
	} l;
	static const wc dot[] = { '.', 0 }, none[] = { 0 };
	int i;

	for (i = 0; i < 10; i++)
		l.s[i] = i == 0 ? "." : "";
	memset(l.c, CHAR_MAX, 14);
	for (i = 0; i < 8; i++)
		l.w[i] = i == 0 ? dot : none;
	return &l;
}
static W int longest_character(void) { return 4; }
static int mb_cur_max = 4;
static W int *p_longest(void) { return &mb_cur_max; }
static W u32 locale_page(void) { return 65001; }

/* ---- the environment ---- */

static W char *c_getenv(const char *name) { return get_env(name); }

static W wc *
c_wgetenv(const wc *name)
{
	char *n = dup8(name), *v = get_env(n);

	free(n);
	return dup16(v);
}

static W int
c_putenv(const char *s)
{
	char *name = strdup(s), *eq = strchr(name, '=');

	if (eq == NULL || eq == name) {
		free(name);
		crt_errno = 22;
		return -1;
	}
	*eq = '\0';
	set_env(name, eq[1] ? eq + 1 : NULL);
	free(name);
	return 0;
}

static W int
c_putenv_s(const char *name, const char *value)
{
	set_env(name, *value ? value : NULL);
	return 0;
}

static W int
c_wputenv(const wc *s)
{
	char *n = dup8(s);
	int r = c_putenv(n);

	free(n);
	return r;
}

/* ---- time: struct tm is nine ints, without what BSD adds ---- */

static int tz_seconds, tz_daylight;
static char tz_std[32] = "UTC", tz_dst[32] = "UTC";
static char *tz_names[2] = { tz_std, tz_dst };

static int *
put_tm(int *out, const struct tm *tm)
{
	if (tm == NULL) {
		crt_errno = 22;
		return NULL;
	}
	memcpy(out, tm, 36);
	return out;
}

static void
get_tm(struct tm *tm, const int *in)
{
	memset(tm, 0, sizeof(*tm));
	memcpy(tm, in, 36);
}

static W i64
c_time64(i64 *out)
{
	i64 t = time(NULL);

	if (out != NULL)
		*out = t;
	return t;
}

static __thread int the_tm[9];
static W int *c_gmtime64(const i64 *t)
{ time_t v = *t; struct tm tm; return put_tm(the_tm, v < 0 ? NULL : gmtime_r(&v, &tm)); }
static W int *c_localtime64(const i64 *t)
{ time_t v = *t; struct tm tm; return put_tm(the_tm, v < 0 ? NULL : localtime_r(&v, &tm)); }
static W int c_gmtime64_s(int *out, const i64 *t)
{ time_t v = *t; struct tm tm; return put_tm(out, v < 0 ? NULL : gmtime_r(&v, &tm)) ? 0 : 22; }
static W int c_localtime64_s(int *out, const i64 *t)
{ time_t v = *t; struct tm tm; return put_tm(out, v < 0 ? NULL : localtime_r(&v, &tm)) ? 0 : 22; }

static i64
make_time(int *in, int utc)
{
	struct tm tm;
	time_t t;

	get_tm(&tm, in);
	t = utc ? timegm(&tm) : mktime(&tm);
	memcpy(in, &tm, 36);
	return t;
}
static W i64 c_mktime64(int *in) { return make_time(in, 0); }
static W i64 c_mkgmtime64(int *in) { return make_time(in, 1); }

static W u64
c_strftime(char *buf, u64 room, const char *f, const int *in)
{
	struct tm tm;

	get_tm(&tm, in);
	return strftime(buf, room, f, &tm);
}

static __thread char time_text[64];
static W char *
c_asctime(const int *in)
{
	struct tm tm;

	get_tm(&tm, in);
	return asctime_r(&tm, time_text);
}

static W char *
c_ctime64(const i64 *t)
{
	time_t v = *t;

	return ctime_r(&v, time_text);
}
static W int c_clock(void)
{ return (i64)clock() * 1000 / CLOCKS_PER_SEC; }

static W void
c_tzset(void)
{
	time_t t = time(NULL);
	struct tm *tm;

	tzset();
	tm = localtime(&t);
	tz_seconds = -(int)(tm->tm_gmtoff - (tm->tm_isdst > 0 ? 3600 : 0));
	tz_daylight = tzname[1] != NULL && *tzname[1] != '\0' &&
	    strcmp(tzname[0], tzname[1]) != 0;
	strlcpy(tz_std, tzname[0], sizeof(tz_std));
	strlcpy(tz_dst, tzname[1], sizeof(tz_dst));
}
static W int *p_timezone(void) { c_tzset(); return &tz_seconds; }
static W int *p_daylight(void) { c_tzset(); return &tz_daylight; }
static W char **p_tzname(void) { c_tzset(); return tz_names; }

/* struct __timeb64 */
static W void
c_ftime64(u8 *out)
{
	struct timespec t;

	c_tzset();
	clock_gettime(CLOCK_REALTIME, &t);
	FIELD(i64, out, 0) = t.tv_sec;
	FIELD(u16, out, 8) = t.tv_nsec / 1000000;
	FIELD(u16, out, 10) = tz_seconds / 60;
	FIELD(u16, out, 12) = 0;
}

static W double c_difftime64(i64 a, i64 b) { return (double)(a - b); }
static W int c_getpid(void) { return getpid(); }

/* The run-time's numbered locks; those of zeroes are free. */
static u8 locks[64][40];
static W void c_lock(u32 n) { EnterCriticalSection(locks[n % 64]); }
static W void c_unlock(u32 n) { LeaveCriticalSection(locks[n % 64]); }

#define U(name)		{ "_" #name, c_##name }
#define B(name)		U(name), C(name)
#define ISX(name)	C(is##name), C(isw##name)

const struct export crt_exports[] = {
	C(atexit), { "_crt_atexit", c_atexit },
	{ "_crt_at_quick_exit", c_atexit }, U(onexit), C(exit),
	{ "_exit", c__exit }, { "_Exit", c__exit }, { "quick_exit", c__exit },
	U(cexit), U(c_exit), U(initterm), U(initterm_e),
	{ "_initialize_onexit_table", initialize_onexit_table },
	{ "_register_onexit_function", register_onexit_function },
	{ "_execute_onexit_table", execute_onexit_table },
	{ "__dllonexit", c_dllonexit }, { "__getmainargs", c_getmainargs },
	{ "__wgetmainargs", c_wgetmainargs },
	{ "_configure_narrow_argv", configure_argv },
	{ "_configure_wide_argv", configure_argv },
	{ "_initialize_narrow_environment", zero },
	{ "_initialize_wide_environment", zero },
	{ "_get_initial_narrow_environment", initial_environment },
	{ "_get_initial_wide_environment", initial_wide_environment },
	{ "__p___argc", p_argc }, { "__p___argv", p_argv },
	{ "__p___wargv", p_wargv }, { "__p__environ", p_environ },
	{ "__p__wenviron", p_wenviron }, { "__p__acmdln", p_acmdln },
	{ "__argc", &argc_ }, { "__argv", &argv_ }, { "_environ", &win_env },
	{ "__initenv", &initenv }, { "_acmdln", &command_line },
	{ "_wcmdln", &command_line16 }, { "__p__wcmdln", p_wcmdln },
	{ "__wargv", &wargv }, { "_wenviron", &wenviron },
	{ "__set_app_type", nothing }, { "_set_app_type", nothing },
	{ "__setusermatherr", nothing }, U(lock),
	U(unlock), { "__lconv_init", zero },
	{ "_set_invalid_parameter_handler", zero },
	{ "_set_new_mode", zero }, { "_set_new_handler", zero },
	{ "_set_error_mode", zero }, { "_set_abort_behavior", zero },
	{ "_seh_filter_exe", zero }, { "_seh_filter_dll", zero },
	{ "_XcptFilter", zero }, { "_get_startup_file_mode", zero },
	{ "_register_thread_local_exe_atexit_callback", nothing },
	{ "_controlfp", zero }, { "_controlfp_s", zero }, { "_clearfp", zero },
	{ "_fpreset", nothing }, { "_configthreadlocale", zero },
	U(errno), { "__doserrno", c_doserrno }, { "_set_errno", set_errno },
	{ "_get_errno", get_errno }, C(abort), U(amsg_exit), U(purecall),
	U(assert), U(wassert), C(signal), C(raise),
	{ "_setjmp", w_setjmp }, { "_setjmpex", w_setjmp },
	{ "__intrinsic_setjmp", w_setjmp }, { "__intrinsic_setjmpex", w_setjmp },
	{ "longjmp", w_longjmp },
	C(malloc), C(calloc), C(realloc), C(free), U(msize),
	U(aligned_malloc), U(aligned_free), { "_malloc_base", c_malloc },
	{ "_calloc_base", c_calloc }, { "_free_base", c_free },
	C(memcpy), C(memmove), C(memset), C(memcmp), C(memchr), C(strlen),
	C(strnlen), C(strcpy), C(strncpy), C(strcat), C(strncat), C(strcmp),
	{ "strcoll", c_strcmp }, C(strncmp), C(strchr), C(strrchr), C(strstr),
	C(strpbrk), C(strspn), C(strcspn), C(strtok),
	{ "strtok_s", c_strtok_r }, B(strdup), B(stricmp),
	{ "_strcmpi", c_stricmp }, { "_stricoll", c_stricmp }, B(strnicmp),
	U(strlwr), U(strupr), U(strrev), C(strcpy_s), C(strncpy_s),
	C(strcat_s), C(memcpy_s), C(strerror), C(strerror_s), C(perror),
	C(atof), C(atoi), C(atol), C(atoll), { "_atoi64", c_atoll }, C(strtod),
	C(strtof), C(strtol), C(strtoul), C(strtoll), C(strtoull),
	{ "_strtoi64", c_strtoll }, { "_strtoui64", c_strtoull }, C(abs),
	{ "labs", c_abs }, C(llabs), { "_abs64", c_llabs }, U(itoa),
	{ "_ltoa", c_itoa }, U(i64toa), U(ultoa), U(ui64toa), C(srand),
	C(rand), C(rand_s), C(qsort), C(bsearch),
	{ "__pctype_func", c_pctype_func }, ISX(upper), ISX(lower), ISX(digit),
	ISX(space), ISX(punct), ISX(cntrl), ISX(xdigit), ISX(alpha), ISX(alnum),
	ISX(graph), ISX(print), U(isctype), C(iswctype), C(tolower),
	C(toupper), { "_tolower", c_tolower }, { "_toupper", c_toupper },
	C(towlower), C(towupper),
	C(wcslen), C(wcsnlen), C(wcscpy), C(wcsncpy), C(wcscat), C(wcscmp),
	C(wcsncmp), U(wcsicmp), U(wcsnicmp), C(wcschr), C(wcsrchr), C(wcsstr),
	C(wcspbrk), B(wcsdup), C(wcstol), C(wcstoul), U(wtoi), C(mbrtowc),
	C(mblen), C(mbtowc), C(wcrtomb), C(mbstowcs), C(wcstombs),
	C(setlocale), C(localeconv),
	{ "___mb_cur_max_func", longest_character },
	{ "__p___mb_cur_max", p_longest }, { "__mb_cur_max", &mb_cur_max },
	{ "___lc_codepage_func", locale_page },
	C(getenv), U(wgetenv), U(putenv), { "putenv", c_putenv }, U(putenv_s),
	U(wputenv), U(time64), U(gmtime64), U(localtime64), U(gmtime64_s),
	U(localtime64_s), U(mktime64), U(mkgmtime64), C(strftime), C(asctime),
	U(ctime64), C(clock), U(tzset), { "tzset", c_tzset }, U(ftime64),
	U(difftime64), { "__timezone", p_timezone },
	{ "__daylight", p_daylight }, { "__tzname", p_tzname },
	{ "_timezone", &tz_seconds }, { "_daylight", &tz_daylight },
	{ "_tzname", tz_names }, B(getpid),
	END
};
