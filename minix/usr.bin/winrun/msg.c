/*
 * user32: messages.  Every thread that asks for one has a queue.  What the
 * display server says comes into it as it is, and becomes a message for a
 * window only when the program looks: where the pointer is and who has the
 * keyboard may have changed by then.
 */
#include "gui.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define WM_SETTEXT	0x0c
#define WM_GETTEXT	0x0d
#define WM_PAINT	0x0f
#define WM_QUIT		0x12
#define WM_TIMER	0x113

struct note { struct note *next; MSG m; int bytes; };
struct sent {
	struct sent *next;
	HANDLE h;
	u32 msg;
	u64 w;
	i64 l, result;
	int done, alone;	/* alone: nobody waits for the answer */
	struct queue *from;
};
struct timer {
	struct timer *next;
	HANDLE h;
	u64 id;
	u32 every, due;
	timerproc f;
};
struct queue {
	struct queue *next;
	u32 thread;
	HANDLE bell;
	struct sent *sent, *now;	/* now: being answered */
	struct note *posted, *hard;	/* hard: from mouse and keyboard */
	struct input *input;
	struct timer *timers;
	int quit, code;
	struct window *focus, *active, *capture;
	HANDLE over;		/* to be told when the pointer leaves it */
	u32 looked, time;
	int sleeps;
	i64 extra;
	POINT pos;
	u32 key, key_due, key_mods;	/* held down, and so repeated */
	HANDLE clicked;		/* for the second click */
	u32 click_time, click_button;
	POINT click_at;
	u8 lead[4];		/* of a character that comes in bytes */
	int leads;
};
static struct queue *queues;
static u8 keys[256];		/* 0x80 down, 1 on */
static u32 mods_now, buttons;
static POINT pointer;		/* on the screen */

/* Process-local hook chains. A sequence number rather than a pointer to the
 * next node lets a callback remove itself or any later callback. */
typedef W i64 (*hookproc)(int, u64, i64);
struct hook {
	struct hook *next;
	u64 sequence;
	u32 thread;
	int kind;
	hookproc proc;
};
static struct hook *hooks;
static u64 sequence;
struct hook_call { int kind; u64 before; };
static __thread struct hook_call *current_call;

static W HANDLE
SetWindowsHookExW(int kind, hookproc proc, HANDLE module, u32 id)
{
	struct thread *t;
	struct hook *a;
	LOCKED;

	if (kind != -1 && kind != 2 && kind != 3 && kind != 4 &&
	    kind != 5 && kind != 7)
		return fail(1426), NULL;
	if (!proc)
		return fail(1427), NULL;
	if (!id)
		return fail(ERROR_ACCESS_DENIED), NULL;
	for (t = threads; t && t->id != id; t = t->next)
		continue;
	if (!t)
		return fail(1444), NULL;
	(void)my_queue();
	if (!(a = malloc(sizeof(*a))))
		return fail(ERROR_NOT_ENOUGH_MEMORY), NULL;
	*a = (struct hook){ hooks, ++sequence, id, kind, proc };
	hooks = a;
	return (HANDLE)(a->sequence * 4 + 1);
}

static W BOOL
UnhookWindowsHookEx(HANDLE h)
{
	struct hook *a, **p;
	LOCKED;

	for (p = &hooks; (a = *p); p = &a->next)
		if ((u64)h == a->sequence * 4 + 1) {
			*p = a->next;
			free(a);
			return 1;
		}
	return fail(1404);
}

i64
run_hook(int kind, int code, u64 wp, i64 lp)
{
	struct hook_call call, *old = current_call;
	struct hook *a;
	hookproc proc = NULL;
	i64 result;
	u64 before = kind == -2 && old ? old->before : ~0ULL;

	if (kind == -2) {
		if (!old)
			return 0;
		kind = old->kind;
	}
	lock();
	for (a = hooks; a; a = a->next)
		if (a->thread == my_id && a->kind == kind && a->sequence < before) {
			call = (struct hook_call){ kind, a->sequence };
			proc = a->proc;
			break;
		}
	unlock(NULL);
	if (!proc)
		return 0;
	current_call = &call;
	result = proc(code, wp, lp);
	current_call = old;
	return result;
}

static W i64
CallNextHookEx(HANDLE h, int code, u64 wp, i64 lp)
{
	return run_hook(-2, code, wp, lp);
}

static W BOOL
CallMsgFilterW(MSG *m, int code)
{
	return run_hook(-1, code, 0, (i64)m) != 0;
}

static void
drop_hooks(void)
{
	struct hook **p, *a;
	LOCKED;

	for (p = &hooks; (a = *p); ) {
		if (a->thread == my_id) {
			*p = a->next;
			free(a);
		} else
			p = &a->next;
	}
}

u32
ticks(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (u32)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}
#define SINCE(a, b)	((int)((a) - (b)))

struct queue *
my_queue(void)
{
	struct queue *q;
	LOCKED;

	if ((q = me->queue) == NULL) {
		if ((q = calloc(1, sizeof(*q))) == NULL)
			die("out of memory");
		q->thread = my_id;
		q->bell = make_event();
		q->next = queues;
		queues = q;
		me->queue = q;
	}
	return q;
}

u32
queue_thread(struct queue *q)
{
	return q->thread;
}

void
poke(struct queue *q)
{
	ring_event(q->bell, 1);
}

int
asleep(struct queue *q)
{
	return q->sleeps || SINCE(ticks(), q->looked) < 500;
}

/* ---- the same message for a procedure of bytes and one of UTF-16 ---- */

enum { T_NONE, T_IN, T_OUT, T_CREATE, T_CHAR, T_LINE, T_ITEM };

static int
text_of(u32 msg)
{
	switch (msg) {
	case WM_SETTEXT: case 0x1a: case 0xc2:
	case 0x180: case 0x181: case 0x18c: case 0x18f: case 0x1a2:
	case 0x143: case 0x14a: case 0x14c: case 0x14d: case 0x158:
		return T_IN;
	case WM_GETTEXT: return T_OUT;
	case 0x01: case 0x81: return T_CREATE;
	case 0x102: case 0x106: return T_CHAR;
	case 0xc4: return T_LINE;
	case 0x189: case 0x148: return T_ITEM;
	default: return T_NONE;
	}
}

static void *
other_text(const void *s, int to_wide)
{
	if (s == NULL || (u64)s < 0x10000)
		return __UNCONST(s);
	return to_wide ? (void *)dup16(s) : (void *)dup8(s);
}

static void
free_text(void *new, const void *old)
{
	if (new != old)
		free(new);
}

/* From one kind of text to the other; units out, the zero not counted. */
static int
turn(const void *from, int from_wide, void *to, int room)
{
	int n;

	if (room <= 0)
		return 0;
	if (from_wide)
		n = to8(from, len16(from), to, room - 1);
	else
		n = to16(from, strlen(from), to, room - 1);
	n = MIN(n, room - 1);
	if (from_wide)
		((char *)to)[n] = 0;
	else
		((wc *)to)[n] = 0;
	return n;
}

static i64
call_turned(wndproc f, HANDLE h, u32 msg, u64 w, i64 l, int to_wide)
{
	u8 create[80];
	void *s, *c;
	char bytes[8];
	wc one[4];
	i64 r = 0;
	int i, n, kind = text_of(msg);
	struct queue *q;

	switch (kind) {
	case T_IN:
		s = other_text((void *)l, to_wide);
		r = f(h, msg, w, (i64)s);
		free_text(s, (void *)l);
		return r;
	case T_CREATE:
		memcpy(create, (void *)l, sizeof(create));
		s = other_text(FIELD(void *, l, 56), to_wide);
		c = other_text(FIELD(void *, l, 64), to_wide);
		FIELD(void *, create, 56) = s;
		FIELD(void *, create, 64) = c;
		r = f(h, msg, w, (i64)create);
		free_text(s, FIELD(void *, l, 56));
		free_text(c, FIELD(void *, l, 64));
		return r;
	case T_OUT:
	case T_LINE:
	case T_ITEM:
		n = kind == T_OUT ? w : kind == T_LINE ? FIELD(u16, l, 0) :
		    f(h, msg == 0x189 ? 0x18a : 0x149, w, 0) + 1;
		if (n <= 0)
			return kind == T_ITEM ? -1 : 0;
		if ((s = calloc(n * 3 + 2, sizeof(wc))) == NULL)
			die("out of memory");
		if (kind == T_LINE)
			FIELD(u16, s, 0) = n;
		r = f(h, msg, kind == T_OUT ? (u64)n * (to_wide ? 1 : 3) : w,
		    (i64)s);
		if (r >= 0)
			r = turn(s, to_wide, (void *)l, kind == T_ITEM ?
			    n * 3 + 1 : n);
		free(s);
		return r;
	case T_CHAR:
		if (!to_wide) {
			one[0] = w;
			n = to8(one, 1, bytes, 8);
			for (i = 0; i < n; i++)
				r = f(h, msg, (u8)bytes[i], l);
			return r;
		}
		q = my_queue();
		q->lead[q->leads++] = w;
		n = q->lead[0] < 0x80 ? 1 : q->lead[0] < 0xe0 ? 2 :
		    q->lead[0] < 0xf0 ? 3 : 4;
		if (q->leads < n)
			return 0;
		q->leads = 0;
		n = to16((char *)q->lead, n, one, 4);
		for (i = 0; i < n; i++)
			r = f(h, msg, one[i], l);
		return r;
	}
	return f(h, msg, w, l);
}

i64
call_proc(wndproc f, int wide, HANDLE h, u32 msg, u64 w, i64 l, int from_wide)
{
	if (control_proc(f) != NULL)
		wide = 1;
	if (wide == from_wide || text_of(msg) == T_NONE)
		return f(h, msg, w, l);
	return call_turned(f, h, msg, w, l, wide);
}

i64
call_window(struct window *w, u32 msg, u64 wp, i64 lp)
{
	struct { i64 lp; u64 wp; u32 message; HANDLE h; } c = { lp, wp, msg, w->t.h };

	run_hook(4, 0, 1, (i64)&c);
	if (window_of(c.h) != w)
		return 0;
	if (trace && msg != 0x20 && msg != 0x84 && msg != 0x200)
		TRACE("%p <- %#x (%#llx, %#llx)", w->t.h, msg,
		    (unsigned long long)wp, (unsigned long long)lp);
	return call_proc(w->proc, w->wide, w->t.h, msg, wp, lp, 1);
}

/* ---- sending ---- */

static void
answer_sent(struct queue *q)
{
	struct sent *s, *was;
	struct window *w;
	int left;
	i64 r;

	for (;;) {
		lock();
		if ((s = q->sent) != NULL)
			q->sent = s->next;
		w = s != NULL ? window_of(s->h) : NULL;
		unlock(NULL);
		if (s == NULL)
			return;
		was = q->now;
		q->now = s;
		r = w != NULL ? call_window(w, s->msg, s->w, s->l) : 0;
		left = q->now != s;	/* ReplyMessage: s is no more */
		q->now = was;
		if (left)
			continue;
		lock();
		if (s->alone)
			free(s);
		else if (!s->done) {
			s->result = r;
			s->done = 1;
			poke(s->from);
		}
		unlock(NULL);
	}
}

static void
hand_over(struct queue *to, struct sent *s)
{
	struct sent **p;
	LOCKED;

	for (p = &to->sent; *p != NULL; p = &(*p)->next)
		;
	*p = s;
	poke(to);
}

/* ms: how long to wait for another thread; the answer says if it came. */
static int
send_waiting(struct window *w, u32 msg, u64 wp, i64 lp, u32 ms, i64 *out)
{
	struct queue *q = my_queue();
	struct sent s = { NULL, w->t.h, msg, wp, lp, 0, 0, 0, q }, **p;
	u32 from = ticks();
	int left;

	if (w->q == q) {
		*out = call_window(w, msg, wp, lp);
		return 1;
	}
	hand_over(w->q, &s);
	for (;;) {
		ring_event(q->bell, 0);
		answer_sent(q);
		if (__atomic_load_n(&s.done, __ATOMIC_ACQUIRE))
			break;
		left = ms == FOREVER ? 0 : (int)ms - SINCE(ticks(), from);
		if (ms != FOREVER && left <= 0) {
			LOCKED;
			for (p = &w->q->sent; *p != NULL && *p != &s;
			    p = &(*p)->next)
				;
			if (*p == NULL)
				break;		/* it is at it: wait */
			*p = s.next;
			poke(q);
			return 0;
		}
		q->sleeps = 1;
		WaitForMultipleObjects(1, &q->bell, 0, ms == FOREVER ?
		    FOREVER : (u32)left);
		q->sleeps = 0;
	}
	while (!__atomic_load_n(&s.done, __ATOMIC_ACQUIRE)) {
		WaitForMultipleObjects(1, &q->bell, 0, 10);
	}
	lock();			/* until it has let go of s */
	unlock(NULL);
	poke(q);
	*out = s.result;
	return 1;
}

i64
tell(struct window *w, u32 msg, u64 wp, i64 lp)
{
	i64 r = 0;

	send_waiting(w, msg, wp, lp, FOREVER, &r);
	return r;
}

i64
send_to(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);

	return w != NULL ? tell(w, msg, wp, lp) : fail(1400);
}

/* ---- posting ---- */

static struct note *
add_note(struct note **where, HANDLE h, u32 msg, u64 w, i64 l, u32 time,
    POINT at)
{
	struct note *n = calloc(1, sizeof(*n));

	if (n == NULL)
		die("out of memory");
	n->m = (MSG){ h, msg, w, l, time, at };
	while (*where != NULL)
		where = &(*where)->next;
	return *where = n;
}

BOOL
post(struct window *w, u32 msg, u64 wp, i64 lp)
{
	LOCKED;

	add_note(&w->q->posted, w->t.h, msg, wp, lp, ticks(), pointer);
	poke(w->q);
	return 1;
}

static BOOL
post_message(HANDLE h, u32 msg, u64 w, i64 l)
{
	struct window *x;
	struct queue *q;
	LOCKED;

	if (h == (HANDLE)0xffff || h == INVALID) {
		for (x = desktop->child; x != NULL; x = x->next)
			post(x, msg, w, l);
		return 1;
	}
	if (h == NULL) {
		q = my_queue();
		add_note(&q->posted, NULL, msg, w, l, ticks(), pointer);
		poke(q);
		return 1;
	}
	if ((x = window_of(h)) == NULL)
		return fail(1400);		/* ERROR_INVALID_WINDOW_HANDLE */
	return post(x, msg, w, l);
}

void
post_quit(int code)
{
	struct queue *q = my_queue();
	LOCKED;

	q->quit = 1;
	q->code = code;
	poke(q);
}

void
put_input(struct window *w, const struct input *in)
{
	struct input **p, *n;
	LOCKED;

	for (p = &w->q->input; (n = *p) != NULL; p = &n->next)
		if (n->next == NULL && n->root == w->t.h &&
		    n->kind == in->kind && (in->kind == IN_MOVE ||
		    in->kind == IN_SIZE)) {
			n->x = in->x;	/* the last place is enough */
			n->y = in->y;
			n->time = in->time;
			return;
		}
	if ((n = *p = calloc(1, sizeof(*n))) == NULL)
		die("out of memory");
	*n = *in;
	n->next = NULL;
	n->root = w->t.h;
	poke(w->q);
}

/* ---- keys ---- */

/* By HID usage: the virtual key, and the scan code (bit 8: extended). */
static const struct { u8 vk; u16 scan; } key_table[] = {
	[0x04] = { 'A', 0x1e }, { 'B', 0x30 }, { 'C', 0x2e }, { 'D', 0x20 },
	{ 'E', 0x12 }, { 'F', 0x21 }, { 'G', 0x22 }, { 'H', 0x23 },
	{ 'I', 0x17 }, { 'J', 0x24 }, { 'K', 0x25 }, { 'L', 0x26 },
	{ 'M', 0x32 }, { 'N', 0x31 }, { 'O', 0x18 }, { 'P', 0x19 },
	{ 'Q', 0x10 }, { 'R', 0x13 }, { 'S', 0x1f }, { 'T', 0x14 },
	{ 'U', 0x16 }, { 'V', 0x2f }, { 'W', 0x11 }, { 'X', 0x2d },
	{ 'Y', 0x15 }, { 'Z', 0x2c },
	{ '1', 2 }, { '2', 3 }, { '3', 4 }, { '4', 5 }, { '5', 6 },
	{ '6', 7 }, { '7', 8 }, { '8', 9 }, { '9', 10 }, { '0', 11 },
	{ 0x0d, 0x1c }, { 0x1b, 1 }, { 0x08, 0x0e }, { 0x09, 0x0f },
	{ 0x20, 0x39 }, { 0xbd, 0x0c }, { 0xbb, 0x0d }, { 0xdb, 0x1a },
	{ 0xdd, 0x1b }, { 0xdc, 0x2b }, { 0xdc, 0x2b }, { 0xba, 0x27 },
	{ 0xde, 0x28 }, { 0xc0, 0x29 }, { 0xbc, 0x33 }, { 0xbe, 0x34 },
	{ 0xbf, 0x35 }, { 0x14, 0x3a },
	{ 0x70, 0x3b }, { 0x71, 0x3c }, { 0x72, 0x3d }, { 0x73, 0x3e },
	{ 0x74, 0x3f }, { 0x75, 0x40 }, { 0x76, 0x41 }, { 0x77, 0x42 },
	{ 0x78, 0x43 }, { 0x79, 0x44 }, { 0x7a, 0x57 }, { 0x7b, 0x58 },
	{ 0x2c, 0x137 }, { 0x91, 0x46 }, { 0x13, 0x45 }, { 0x2d, 0x152 },
	{ 0x24, 0x147 }, { 0x21, 0x149 }, { 0x2e, 0x153 }, { 0x23, 0x14f },
	{ 0x22, 0x151 }, { 0x27, 0x14d }, { 0x25, 0x14b }, { 0x28, 0x150 },
	{ 0x26, 0x148 }, { 0x90, 0x145 }, { 0x6f, 0x135 }, { 0x6a, 0x37 },
	{ 0x6d, 0x4a }, { 0x6b, 0x4e }, { 0x0d, 0x11c }, { 0x61, 0x4f },
	{ 0x62, 0x50 }, { 0x63, 0x51 }, { 0x64, 0x4b }, { 0x65, 0x4c },
	{ 0x66, 0x4d }, { 0x67, 0x47 }, { 0x68, 0x48 }, { 0x69, 0x49 },
	{ 0x60, 0x52 }, { 0x6e, 0x53 }, { 0xe2, 0x56 }, { 0x5d, 0x15d },
	[0xe0] = { 0x11, 0x1d }, { 0x10, 0x2a }, { 0x12, 0x38 },
	{ 0x5b, 0x15b }, { 0x11, 0x11d }, { 0x10, 0x36 }, { 0x12, 0x138 },
	{ 0x5c, 0x15c },
};
enum { M_SHIFT = 1, M_CTRL = 2, M_ALT = 4, M_SUPER = 8, M_CAPS = 16,
    M_NUM = 32, M_SECOND = 64 };

/* The keypad's keys without Num Lock: 1 to 9, 0 and the point. */
static const u8 pad_vk[] = { 0x23, 0x28, 0x22, 0x25, 0x0c, 0x27, 0x24, 0x26,
    0x21, 0x2d, 0x2e };

static int
vk_of(u32 code, u32 mods)
{
	code &= 0xffff;
	if (code >= NELEM(key_table))
		return 0;
	if (code >= 0x59 && code <= 0x63 && !(mods & M_NUM))
		return pad_vk[code - 0x59];
	return key_table[code].vk;
}

/* The two layouts of the toolkit's keymap.rs, from 0x04 to 0x38. */
static const wc *const layouts[2][2] = {
	{ u"abcdefghijklmnopqrstuvwxyz1234567890     -=[]\\ ;'`,./",
	  u"ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()     _+{}| :\"~<>?" },
	{ u"фисвуапршолдьтщзйкыегмцчня1234567890     -=хъ\\ жэёбю.",
	  u"ФИСВУАПРШОЛДЬТЩЗЙКЫЕГМЦЧНЯ!\"№;%:?*()     _+ХЪ/ ЖЭЁБЮ," },
};

/* What a virtual key writes, or 0. */
static u32
char_of(int vk, const u8 *state, u32 second)
{
	int shifted = state[0x10] >> 7, ctrl = state[0x11] >> 7, i;
	const wc *const *t = layouts[second != 0];
	wc c;

	switch (vk) {
	case 0x0d: return ctrl ? '\n' : '\r';
	case 0x08: return ctrl ? 0x7f : '\b';
	case 0x09: return ctrl ? 0 : '\t';
	case 0x1b: return 0x1b;
	case 0x20: return ' ';
	case 0x6a: return '*';
	case 0x6b: return '+';
	case 0x6d: return '-';
	case 0x6e: return '.';
	case 0x6f: return '/';
	}
	if (vk >= 0x60 && vk <= 0x69)
		return '0' + vk - 0x60;
	for (i = 4; i <= 0x38; i++)
		if (key_table[i].vk == vk && i != 0x32)
			break;
	if (i > 0x38 || (i >= 0x28 && i <= 0x2c))
		return 0;
	if (ctrl && !(state[0x12] & 0x80)) {
		c = layouts[0][1][i - 4];
		return c >= 'A' && c <= 'Z' ? c - '@' : c == '{' ? 0x1b :
		    c == '}' ? 0x1d : c == '|' ? 0x1c : 0;
	}
	c = t[0][i - 4];
	/* Caps Lock is for letters alone. */
	if ((state[0x14] & 1) && upper16(c) != c)
		shifted = !shifted;
	return t[shifted][i - 4];
}

static u32
scan_of(int vk)
{
	u32 i;

	for (i = 0; i < NELEM(key_table); i++)
		if (key_table[i].vk == vk)
			return key_table[i].scan;
	return 0;
}

void
translate(const MSG *m)
{
	struct queue *q = my_queue();
	u32 c;
	LOCKED;

	if (m->message != 0x100 && m->message != 0x104)
		return;
	if ((c = char_of(m->wParam, keys, mods_now & M_SECOND)) == 0)
		return;
	add_note(&q->posted, m->hwnd, m->message + 2, c, m->lParam, m->time,
	    m->pt);
}

static void
key_message(struct queue *q, u32 code, u32 mods, int down, int again)
{
	int vk = vk_of(code, mods), one = 0, sys;
	u32 scan = key_table[code & 0xff].scan;
	struct window *w;
	u32 msg;
	i64 l;
	LOCKED;

	if (vk == 0)
		return;
	mods_now = mods;
	if ((code & 0xf8) == 0xe0 && (code & 3) != 3)
		one = (int[]){ 0xa2, 0xa0, 0xa4 }[code & 3] +
		    ((code & 4) != 0);
	if (down && !(keys[vk] & 0x80))
		keys[vk] ^= 1;
	l = 1 | (i64)(scan & 0x1ff) << 16 | (i64)(keys[vk] >> 7) << 30;
	if (down)
		keys[vk] |= 0x80;
	else {
		keys[vk] &= ~0x80;
		l |= 1LL << 31 | 1LL << 30;
	}
	if (one != 0)
		keys[one] = keys[vk];
	keys[0x14] = (keys[0x14] & 0x80) | ((mods & M_CAPS) != 0);
	keys[0x90] = (keys[0x90] & 0x80) | ((mods & M_NUM) != 0);
	if ((w = q->focus) == NULL && (w = q->active) == NULL)
		return;
	/* With Alt, but not with Ctrl too, it is for the menu. */
	sys = q->focus == NULL || vk == 0x79 || (vk == 0x12 &&
	    !(keys[0x11] & 0x80)) || ((keys[0x12] & 0x80) &&
	    !(keys[0x11] & 0x80));
	if (keys[0x12] & 0x80)
		l |= 1 << 29;
	msg = (sys ? 0x104 : 0x100) + !down;
	add_note(&q->hard, w->t.h, msg, vk, (int)l, ticks(), pointer);
}

static void
let_go_of_keys(struct queue *q)
{
	int i;

	q->key = 0;
	for (i = 0; i < 256; i++)
		keys[i] &= 1;
	buttons = 0;
}

/* ---- who has the keyboard ---- */

struct window *focused(void) { return my_queue()->focus; }
struct window *active(void) { return my_queue()->active; }

void
set_focus(struct window *w)
{
	struct queue *q = my_queue();
	struct window *was = q->focus;
	HANDLE new = w ? w->t.h : NULL, old = was ? was->t.h : NULL;

	if (was == w || (w != NULL && w->q != q))
		return;
	if (run_hook(5, 9, (u64)new, (i64)old) || q->focus != was ||
	    (w && window_of(new) != w))
		return;
	q->focus = w;
	if (was != NULL)
		tell(was, 8, w != NULL ? (u64)w->t.h : 0, 0);
	if (q->focus == w && w != NULL)
		tell(w, 7, (u64)old, 0);
}

void
activate(struct window *w)
{
	struct queue *q = my_queue();
	struct window *was = q->active;

	if (was == w || (w != NULL && w->q != q))
		return;
	q->active = w;
	if (was != NULL && !was->dying) {
		tell(was, 0x86, 0, 0);
		tell(was, 6, 0, w != NULL ? (i64)w->t.h : 0);
		if (w == NULL)
			tell(was, 0x1c, 0, 0);
	}
	if (w != NULL && q->active == w) {
		if (was == NULL)
			tell(w, 0x1c, 1, 0);
		tell(w, 0x86, 1, 0);
		tell(w, 6, 1, was != NULL ? (i64)was->t.h : 0);
	} else if (w == NULL)
		set_focus(NULL);
}

/* The one to have it when w has gone: its owner, or any other. */
void
forget_active(struct window *w)
{
	struct queue *q = my_queue();
	struct window *n;

	if (q->active != w)
		return;
	n = w->owner;
	if (n == NULL || !(n->style & WS_VISIBLE) || (n->style & WS_DISABLED))
		for (n = desktop->child; n != NULL; n = n->next)
			if (n != w && n->q == q && (n->style & WS_VISIBLE) &&
			    !(n->style & WS_DISABLED) && !n->dying)
				break;
	activate(n);
}

/* ---- the mouse ---- */

#define PACK(x, y)	((i64)(int)((u32)(u16)(x) | (u32)(u16)(y) << 16))

static u32
held(void)
{
	return buttons | (keys[0x10] & 0x80 ? 4 : 0) |
	    (keys[0x11] & 0x80 ? 8 : 0);
}

/* The window at a place of w's client area, asking those that may let it
 * through; *part is what it says. */
static struct window *
at_point(struct window *w, POINT p, int *part)
{
	struct window *c, *found;
	POINT o = origin(root_of(w));

	(void)o;
	for (c = w->child; c != NULL; c = c->next) {
		POINT in = { p.x - c->r.left - c->edge,
		    p.y - c->r.top - c->edge };

		if (!(c->style & WS_VISIBLE) || p.x < c->r.left ||
		    p.y < c->r.top || p.x >= c->r.right || p.y >= c->r.bottom)
			continue;
		if (c->style & WS_DISABLED)
			break;
		if ((found = at_point(c, in, part)) != NULL)
			return found;
	}
	{
		struct window *r = root_of(w);
		POINT at = origin(w);

		*part = tell(w, 0x84, 0, PACK(p.x + at.x + r->r.left,
		    p.y + at.y + r->r.top));
	}
	return *part == -1 ? NULL : w;
}

static void
leave_window(struct queue *q, struct window *now_)
{
	HANDLE h = q->over;

	if (h == NULL || (now_ != NULL && now_->t.h == h))
		return;
	q->over = NULL;
	lock();
	add_note(&q->hard, h, 0x2a3, 0, 0, ticks(), pointer);
	unlock(NULL);
}

static void
mouse_message(struct queue *q, struct window *root, const struct input *in)
{
	struct window *w;
	POINT p = { in->x, in->y }, o;
	int part = 1, button = in->code;
	struct note *n;
	u32 msg = 0x200;
	u64 wp;

	if (in->kind == IN_WHEEL) {
		if ((w = q->focus) == NULL)
			w = root;
		lock();
		wp = held();
		if (in->y)
			add_note(&q->hard, w->t.h, 0x20a,
			    wp | (u32)in->y << 16, PACK(pointer.x, pointer.y),
			    in->time, pointer);
		if (in->x)
			add_note(&q->hard, w->t.h, 0x20e,
			    wp | (u32)in->x << 16, PACK(pointer.x, pointer.y),
			    in->time, pointer);
		unlock(NULL);
		return;
	}
	cursor_enter(root, p);
	pointer = (POINT){ root->r.left + p.x, root->r.top + p.y };
	if (in->kind == IN_BUTTON) {
		static const u8 bit[] = { 0, 1, 2, 0x10 };

		if (button < 1 || button > 3)
			return;
		msg = (button == 1 ? 0x201 : button == 2 ? 0x204 : 0x207) +
		    !in->on;
		buttons = in->on ? buttons | bit[button] :
		    buttons & ~bit[button];
		keys[button == 3 ? 4 : button] = in->on ? 0x80 : 0;
	}
	if ((w = q->capture) == NULL) {
		if (root->style & WS_DISABLED) {
			/* Under a window that has to be answered first. */
			leave_window(q, NULL);
			return;
		}
		w = at_point(root, (POINT){ p.x, p.y - root->menu_height }, &part);
		leave_window(q, w);
		if (w == NULL)
			return;
		if (in->kind == IN_BUTTON && in->on) {
			i64 r = tell(w, 0x21, (u64)root->t.h,
			    PACK(part, msg));

			if (r != 3 && r != 4)
				activate(root);
			if (r == 2 || r == 4)
				return;
		}
		tell(w, 0x20, (u64)w->t.h, PACK(part, msg));
	} else
		leave_window(q, w);
	if (window_of(w->t.h) == NULL)
		return;
	if (part == 5 && msg == 0x201) {
		menu_click(w, p.x);
		return;
	}
	if (part == 6 || part == 7 || w->tracking) {
		o = origin(w);
		if (bar_mouse(w, msg, p.x - o.x, p.y - o.y))
			return;
	}
	if (part != 1)
		return;
	lock();
	o = origin(w);
	if (root_of(w) != root) {
		p.x += root->r.left - root_of(w)->r.left;
		p.y += root->r.top - root_of(w)->r.top;
	}
	p.x -= o.x;
	p.y -= o.y;
	if (in->kind == IN_BUTTON && in->on) {
		int twice = (w->class->style & 8) && q->clicked == w->t.h &&
		    q->click_button == in->code &&
		    SINCE(in->time, q->click_time) < 500 &&
		    abs(pointer.x - q->click_at.x) < 5 &&
		    abs(pointer.y - q->click_at.y) < 5;

		q->clicked = twice ? NULL : w->t.h;
		q->click_button = in->code;
		q->click_time = in->time;
		q->click_at = pointer;
		msg += twice ? 2 : 0;
	}
	for (n = q->hard; n != NULL && n->next != NULL; n = n->next)
		;
	if (msg == 0x200 && n != NULL && n->m.message == msg &&
	    n->m.hwnd == w->t.h) {
		n->m.lParam = PACK(p.x, p.y);
		n->m.wParam = held();
		n->m.pt = pointer;
	} else
		add_note(&q->hard, w->t.h, msg, held(), PACK(p.x, p.y),
		    in->time, pointer);
	unlock(NULL);
}

static void
take_input(struct queue *q, const struct input *in)
{
	struct window *root = window_of(in->root), *o;

	if (root == NULL)
		return;
	switch (in->kind) {
	case IN_KEY:
		key_message(q, in->code, in->mods, in->on, 0);
		if (!in->on && q->key == in->code)
			q->key = 0;
		else if (in->on && (in->code & 0xf8) != 0xe0) {
			q->key = in->code;
			q->key_mods = in->mods;
			q->key_due = ticks() + 500;
		}
		return;
	case IN_FOCUS:
		/*
		 * Also on the way in: a window that closed itself on a key
		 * (a message box, Enter) hears neither its release nor the
		 * loss of the focus, and the key would repeat for ever.
		 */
		let_go_of_keys(q);
		mods_now = in->mods;
		if (!in->on) {
			if (q->active == root)
				activate(NULL);
			return;
		}
		/* A window that waits for an answer to another has none. */
		for (o = desktop->child; (root->style & WS_DISABLED) &&
		    o != NULL; o = o->next)
			if (o->owner == root && (o->style & WS_VISIBLE)) {
				root = o;
				break;
			}
		if (!(root->style & WS_DISABLED))
			activate(root);
		return;
	case IN_SIZE:
		set_pos(root, NULL, 0, 0, in->x, in->y, 0x16);
		lock();
		if (root->surface != NULL)	/* an answer in any case */
			damaged(root, &(RECT){ 0, 0, 1, 1 });
		unlock(NULL);
		return;
	case IN_CLOSE:
		if (!(root->style & WS_DISABLED))
			post(root, 0x112, 0xf060, 0);
		return;
	case IN_LEAVE:
		cursor_enter(NULL, (POINT){ 0, 0 });
		leave_window(q, NULL);
		return;
	default:
		mouse_message(q, root, in);
	}
}

/* ---- timers ---- */

void
set_timer(struct window *w, u64 id, u32 ms, timerproc f)
{
	struct queue *q = my_queue();
	struct timer *t;
	HANDLE h = w != NULL ? w->t.h : NULL;
	LOCKED;

	if (w != NULL)
		q = w->q;
	for (t = q->timers; t != NULL; t = t->next)
		if (t->h == h && t->id == id)
			break;
	if (t == NULL) {
		if ((t = calloc(1, sizeof(*t))) == NULL)
			die("out of memory");
		t->next = q->timers;
		q->timers = t;
	}
	t->h = h;
	t->id = id;
	t->every = MAX(10, MIN(ms, 0x7fffffff));
	t->due = ticks() + t->every;
	t->f = f;
	poke(q);
}

int
kill_timer(struct window *w, u64 id)
{
	struct queue *q = w != NULL ? w->q : my_queue();
	HANDLE h = w != NULL ? w->t.h : NULL;
	struct timer **p, *t;
	LOCKED;

	for (p = &q->timers; (t = *p) != NULL; p = &t->next)
		if (t->h == h && t->id == id) {
			*p = t->next;
			free(t);
			return 1;
		}
	return 0;
}

/* ---- the next message ---- */

static struct { struct window *w; int x, y, cx, cy, hidden, on; u32 due; }
    caret;

static int
fits(const MSG *m, struct window *w, int threads_, u32 lo, u32 hi)
{
	struct window *x;

	if ((lo != 0 || hi != 0) && (m->message < lo || m->message > hi))
		return 0;
	if (threads_)
		return m->hwnd == NULL;
	if (w == NULL)
		return 1;
	for (x = window_of(m->hwnd); x != NULL; x = x->parent)
		if (x == w)
			return 1;
	return 0;
}

static int
pick(struct queue *q, struct note **p, MSG *m, struct window *w, int threads_,
    u32 lo, u32 hi, u32 how)
{
	struct note *n;
	LOCKED;

	for (; (n = *p) != NULL; p = &n->next) {
		if (!fits(&n->m, w, threads_, lo, hi))
			continue;
		*m = n->m;
		if (how & 1) {
			*p = n->next;
			free(n);
		}
		q->time = m->time;
		q->pos = m->pt;
		return 1;
	}
	return 0;
}

/* A message, or 0 if there is none now.  how: 1 takes it out. */
int
next_message(MSG *m, struct window *w, u32 lo, u32 hi, u32 how)
{
	struct queue *q = my_queue();
	int threads_ = w == (void *)-1;
	struct input *in;
	struct window *x;
	struct timer *t;
	u32 now_ = ticks();

	if (threads_)
		w = NULL;
	ring_event(q->bell, 0);
	lock();
	q->looked = now_;
	pong();
	unlock(NULL);
	answer_sent(q);
	if (pick(q, &q->posted, m, w, threads_, lo, hi, how))
		return 1;
again:
	while (!pick(q, &q->hard, m, w, threads_, lo, hi, how)) {
		lock();
		if ((in = q->input) != NULL)
			q->input = in->next;
		unlock(NULL);
		if (in == NULL) {
			if (q->key == 0 || SINCE(now_, q->key_due) < 0)
				goto no_input;
			q->key_due = now_ + 33;
			key_message(q, q->key, q->key_mods, 1, 1);
			continue;
		}
		take_input(q, in);
		free(in);
		if (q->posted != NULL &&
		    pick(q, &q->posted, m, w, threads_, lo, hi, how))
			return 1;
	}
	if (m->message == 0x100 || m->message == 0x101 ||
	    m->message == 0x104 || m->message == 0x105) {
		if (run_hook(2, how & 1 ? 0 : 3, m->wParam, m->lParam) && (how & 1))
			goto again;
	} else if (m->message >= 0x200 && m->message <= 0x20e) {
		struct { POINT pt; HANDLE h; u32 hit; u64 extra; } mouse = {
		    m->pt, m->hwnd, 1, 0 };

		if (run_hook(7, how & 1 ? 0 : 3, m->message, (i64)&mouse) && (how & 1))
			goto again;
	}
	return 1;
no_input:
	*m = (MSG){ NULL, WM_QUIT, q->code, 0, now_, pointer };
	if (q->quit && fits(m, NULL, 0, lo, hi)) {
		if (how & 1)
			q->quit = 0;
		return 1;
	}
	lock();
	x = threads_ ? NULL : paintable(w != NULL ? w : desktop, q);
	unlock(NULL);
	*m = (MSG){ x != NULL ? x->t.h : NULL, WM_PAINT, 0, 0, now_, pointer };
	if (x != NULL && fits(m, NULL, 0, lo, hi))
		return 1;
	lock();
	for (t = q->timers; t != NULL; t = t->next) {
		*m = (MSG){ t->h, WM_TIMER, t->id, (i64)t->f, now_, pointer };
		if (SINCE(now_, t->due) >= 0 &&
		    fits(m, w, threads_, lo, hi)) {
			if (how & 1)
				t->due = now_ + t->every;
			unlock(NULL);
			return 1;
		}
	}
	if (caret.w != NULL && caret.w->q == q && !caret.hidden &&
	    SINCE(now_, caret.due) >= 0) {
		struct window *c = caret.w;

		if (caret.on) {
			hide_caret(c);
			caret.hidden--;
		} else
			draw_caret(c);
		caret.due = now_ + 530;
	}
	present(0);
	unlock(NULL);
	return 0;
}

/* How long nothing can happen by itself. */
static u32
until_next(struct queue *q)
{
	u32 now_ = ticks();
	int ms = 0x7fffffff;
	struct timer *t;
	LOCKED;

	for (t = q->timers; t != NULL; t = t->next)
		ms = MIN(ms, SINCE(t->due, now_));
	if (q->key != 0)
		ms = MIN(ms, SINCE(q->key_due, now_));
	if (caret.w != NULL && caret.w->q == q && !caret.hidden)
		ms = MIN(ms, SINCE(caret.due, now_));
	return ms == 0x7fffffff ? FOREVER : (u32)MAX(0, ms);
}

/* Wait for a message, for one of n objects or for so long. */
static u32
wait_messages(u32 n, const HANDLE *h, BOOL all, u32 ms, int have)
{
	struct queue *q = my_queue();
	HANDLE o[64];
	u32 from = ticks(), r, w, left = ms;
	MSG m;

	if (n > 63)
		return fail(ERROR_INVALID_PARAMETER), 0xffffffff;
	memcpy(o, h, n * sizeof(*h));
	o[n] = q->bell;
	for (;;) {
		if (have && next_message(&m, NULL, 0, 0, 0))
			return n;
		lock();
		present(0);
		unlock(NULL);
		if ((w = until_next(q)) > left)
			w = left;
		q->sleeps = 1;
		r = WaitForMultipleObjects(n + 1, o, all, w);
		q->sleeps = 0;
		answer_sent(q);
		if (r != 0x102 && r != n)
			return r;
		if (r == n && !have)
			return n;
		if (ms != FOREVER) {
			if (SINCE(ticks(), from) >= (int)ms)
				return 0x102;
			left = ms - (ticks() - from);
		}
		/* A timer of the queue, or something that was for us. */
		if (next_message(&m, NULL, 0, 0, 0))
			return n;
	}
}

void
dispatch(const MSG *m)
{
	struct window *w = window_of(m->hwnd);

	if (m->message == WM_TIMER && m->lParam != 0)
		((timerproc)m->lParam)(m->hwnd, WM_TIMER, m->wParam, m->time);
	else if (w != NULL)
		call_window(w, m->message, m->wParam, m->lParam);
}

/* ---- the end of a window and of a thread ---- */

static void
drop_notes(struct note **p, HANDLE h)
{
	struct note *n;

	while ((n = *p) != NULL)
		if (n->m.hwnd == h) {
			*p = n->next;
			free(n);
		} else
			p = &n->next;
}

void
window_gone(struct window *w)
{
	struct queue *q = w->q;
	struct timer **t, *old;
	LOCKED;

	drop_notes(&q->posted, w->t.h);
	drop_notes(&q->hard, w->t.h);
	for (t = &q->timers; (old = *t) != NULL; )
		if (old->h == w->t.h) {
			*t = old->next;
			free(old);
		} else
			t = &old->next;
	if (q->focus == w)
		q->focus = NULL;
	if (q->active == w)
		q->active = NULL;
	if (q->capture == w)
		q->capture = NULL;
	if (q->over == w->t.h)
		q->over = NULL;
	if (caret.w == w)
		caret.w = NULL;
}

void
queue_ended(void)
{
	struct queue *q = me->queue, **p;
	struct window *w;
	struct sent *s;

	drop_hooks();
	if (q == NULL)
		return;
	for (;;) {
		for (w = desktop->child; w != NULL && w->q != q; w = w->next)
			;
		if (w == NULL)
			break;
		destroy(w);
	}
	LOCKED;
	while ((s = q->sent) != NULL) {
		q->sent = s->next;
		s->done = 1;
		if (s->from != NULL && !s->alone)
			poke(s->from);
	}
	for (p = &queues; *p != q; p = &(*p)->next)
		;
	*p = q->next;
	close_handle(q->bell);
	while (q->timers != NULL)
		kill_timer(window_of(q->timers->h), q->timers->id);
	me->queue = NULL;
	free(q);
}

/* ---- the caret ---- */

static void
flip_caret(void)
{
	struct dc *d;
	RECT r = { caret.x, caret.y, caret.x + caret.cx, caret.y + caret.cy };

	if (!shown(caret.w))
		return;
	d = new_dc();
	d->win = caret.w;
	invert(d, &r);
	free_dc(d);
	caret.on = !caret.on;
}

void
hide_caret(struct window *w)
{
	LOCKED;

	if (caret.w != w || w == NULL)
		return;
	if (caret.on)
		flip_caret();
	caret.hidden++;
}

void
draw_caret(struct window *w)
{
	LOCKED;

	if (caret.w != w || w == NULL)
		return;
	if (caret.hidden > 0)
		caret.hidden--;
	if (caret.hidden == 0 && !caret.on) {
		flip_caret();
		caret.due = ticks() + 530;
	}
}

static W BOOL
CreateCaret(HANDLE h, HANDLE bitmap, int w, int high)
{
	struct window *x = window_of(h);
	LOCKED;

	if (x == NULL)
		return 0;
	if (caret.w != NULL)
		hide_caret(caret.w);
	caret.w = x;
	caret.cx = MAX(1, w);
	caret.cy = MAX(1, high);
	caret.x = caret.y = 0;
	caret.hidden = 1;
	caret.on = 0;
	return 1;
}

static W BOOL
DestroyCaret(void)
{
	LOCKED;

	if (caret.w == NULL)
		return 0;
	hide_caret(caret.w);
	caret.w = NULL;
	return 1;
}

static W BOOL
SetCaretPos(int x, int y)
{
	struct window *w = caret.w;
	LOCKED;

	if (w == NULL)
		return 0;
	hide_caret(w);
	caret.x = x;
	caret.y = y;
	draw_caret(w);
	return 1;
}
static W BOOL GetCaretPos(POINT *p)
{ *p = (POINT){ caret.x, caret.y }; return 1; }
static W BOOL ShowCaret(HANDLE h)
{
	LOCKED;
	if (caret.w == NULL || (h != NULL && caret.w->t.h != h)) return 0;
	draw_caret(caret.w);
	return 1;
}
static W BOOL HideCaret(HANDLE h)
{
	LOCKED;
	if (caret.w == NULL || (h != NULL && caret.w->t.h != h)) return 0;
	hide_caret(caret.w);
	return 1;
}
static W u32 GetCaretBlinkTime(void) { return 530; }

/* For the controls. */
void
new_caret(struct window *w, int cx, int cy)
{
	if (w != NULL)
		CreateCaret(w->t.h, NULL, cx, cy);
	else
		DestroyCaret();
}
void
put_caret(struct window *w, int x, int y)
{
	if (caret.w == w)
		SetCaretPos(x, y);
}

/* ---- what programs call ---- */

static int
get(MSG *m, HANDLE h, u32 lo, u32 hi)
{
	struct window *w = h == INVALID ? (void *)-1 : window_of(h);
	struct queue *q = my_queue();
	u32 ms;

	if (h != NULL && w == NULL)
		return fail(1400), -1;
	while (!next_message(m, w, lo, hi, 1)) {
		if ((ms = until_next(q)) == 0)
			continue;
		q->sleeps = 1;
		WaitForMultipleObjects(1, &q->bell, 0, ms);
		q->sleeps = 0;
	}
	run_hook(3, 0, 1, (i64)m);
	return m->message != WM_QUIT;
}

int
wait_message(MSG *m)
{
	return get(m, NULL, 0, 0);
}

/* A character in bytes: the others come next. */
static void
in_bytes(MSG *m, int taken)
{
	struct queue *q = my_queue();
	struct note *n, **p = &q->posted;
	wc c = m->wParam;
	char b[8];
	int i, len;

	if ((m->message != 0x102 && m->message != 0x106) ||
	    m->lParam == -1 || c < 0x80)
		return;
	len = to8(&c, 1, b, 8);
	m->wParam = (u8)b[0];
	if (!taken)
		return;
	LOCKED;
	for (i = 1; i < len; i++) {
		if ((n = calloc(1, sizeof(*n))) == NULL)
			die("out of memory");
		n->m = *m;
		n->m.wParam = (u8)b[i];
		n->m.lParam = -1;	/* this one is a byte already */
		n->next = *p;
		*p = n;
		p = &n->next;
	}
}

static W BOOL GetMessageW(MSG *m, HANDLE h, u32 lo, u32 hi)
{ return get(m, h, lo, hi); }
static W BOOL GetMessageA(MSG *m, HANDLE h, u32 lo, u32 hi)
{
	int r = get(m, h, lo, hi);

	in_bytes(m, 1);
	return r;
}
static W BOOL
PeekMessageW(MSG *m, HANDLE h, u32 lo, u32 hi, u32 how)
{
	struct window *w = h == INVALID ? (void *)-1 : window_of(h);

	if (!next_message(m, w, lo, hi, how))
		return 0;
	run_hook(3, 0, how & 1, (i64)m);
	return 1;
}
static W BOOL
PeekMessageA(MSG *m, HANDLE h, u32 lo, u32 hi, u32 how)
{
	if (!PeekMessageW(m, h, lo, hi, how))
		return 0;
	in_bytes(m, how & 1);
	return 1;
}
static W BOOL
TranslateMessage(const MSG *m)
{
	translate(m);
	return m->message == 0x100 || m->message == 0x104;
}
static W i64
DispatchMessageW(const MSG *m)
{
	struct window *w = window_of(m->hwnd);

	if (w == NULL || m->message == WM_TIMER)
		return dispatch(m), 0;
	return call_window(w, m->message, m->wParam, m->lParam);
}
static W i64
DispatchMessageA(const MSG *m)
{
	struct window *w = window_of(m->hwnd);

	if (w == NULL || m->message == WM_TIMER)
		return dispatch(m), 0;
	return call_proc(w->proc, w->wide, m->hwnd, m->message, m->wParam,
	    m->lParam, 0);
}

static W i64
SendMessageW(HANDLE h, u32 msg, u64 w, i64 l)
{
	struct window *x;

	if (h == (HANDLE)0xffff) {
		HANDLE all[64];
		int n = 0;

		lock();
		for (x = desktop->child; x != NULL && n < 64; x = x->next)
			all[n++] = x->t.h;
		unlock(NULL);
		while (n > 0)
			send_to(all[--n], msg, w, l);
		return 1;
	}
	return send_to(h, msg, w, l);
}
static W i64
SendMessageA(HANDLE h, u32 msg, u64 w, i64 l)
{
	struct window *x = window_of(h);

	/* A procedure of bytes gets what is there. */
	if (x != NULL && x->q == my_queue())
		return call_proc(x->proc, x->wide, h, msg, w, l, 0);
	return call_proc(SendMessageW, 1, h, msg, w, l, 0);
}

static W BOOL PostMessageW(HANDLE h, u32 msg, u64 w, i64 l)
{ return post_message(h, msg, w, l); }

static W BOOL
SendNotifyMessageW(HANDLE h, u32 msg, u64 w, i64 l)
{
	struct window *x = window_of(h);
	struct sent *s;

	if (x == NULL)
		return fail(1400);
	if (x->q == my_queue()) {
		call_window(x, msg, w, l);
		return 1;
	}
	if ((s = calloc(1, sizeof(*s))) == NULL)
		die("out of memory");
	*s = (struct sent){ .h = h, .msg = msg, .w = w, .l = l, .alone = 1 };
	hand_over(x->q, s);
	return 1;
}

static W i64
SendMessageTimeoutW(HANDLE h, u32 msg, u64 w, i64 l, u32 how, u32 ms,
    u64 *result)
{
	struct window *x = window_of(h);
	i64 r = 0;

	if (x == NULL)
		return fail(1400);
	if (!send_waiting(x, msg, w, l, ms, &r))
		return fail(1460);
	if (result != NULL)
		*result = r;
	return 1;
}

static W BOOL
PostThreadMessageW(u32 id, u32 msg, u64 w, i64 l)
{
	struct queue *q;
	LOCKED;

	for (q = queues; q != NULL; q = q->next)
		if (q->thread == id) {
			add_note(&q->posted, NULL, msg, w, l, ticks(),
			    pointer);
			poke(q);
			return 1;
		}
	return fail(1444);		/* ERROR_INVALID_THREAD_ID */
}

static W void PostQuitMessage(int code) { post_quit(code); }
static W BOOL
ReplyMessage(i64 r)
{
	struct queue *q = my_queue();
	struct sent *s = q->now;
	LOCKED;

	if (s == NULL || s->alone)
		return 0;
	/* s is the sender's own memory, and the sender goes on from here. */
	s->result = r;
	s->done = 1;
	q->now = NULL;
	poke(s->from);
	return 1;
}
static W BOOL InSendMessage(void) { return my_queue()->now != NULL; }
static W u32 InSendMessageEx(void *p) { return my_queue()->now != NULL; }
static W u32 GetMessagePos(void)
{ struct queue *q = my_queue(); return PACK(q->pos.x, q->pos.y); }
static W int GetMessageTime(void) { return my_queue()->time; }
static W i64 GetMessageExtraInfo(void) { return my_queue()->extra; }
static W i64
SetMessageExtraInfo(i64 v)
{
	struct queue *q = my_queue();
	i64 was = q->extra;

	q->extra = v;
	return was;
}
static W BOOL
WaitMessage(void)
{
	return wait_messages(0, NULL, 0, FOREVER, 1) == 0;
}
static W u32
MsgWaitForMultipleObjects(u32 n, const HANDLE *h, BOOL all, u32 ms, u32 mask)
{ return wait_messages(n, h, all, ms, 0); }
static W u32
MsgWaitForMultipleObjectsEx(u32 n, const HANDLE *h, u32 ms, u32 mask, u32 how)
{ return wait_messages(n, h, how & 1, ms, how & 4); }
static W u32
GetQueueStatus(u32 mask)
{
	struct queue *q = my_queue();
	u32 v;
	LOCKED;

	v = (q->posted != NULL ? 8 : 0) | (q->hard != NULL ||
	    q->input != NULL ? 7 : 0) | (q->sent != NULL ? 0x40 : 0) |
	    (paintable(desktop, q) != NULL ? 0x20 : 0);
	v &= mask;
	return v | v << 16;
}
static W BOOL GetInputState(void) { return (GetQueueStatus(7) & 7) != 0; }

static u64 last_timer = 0x7f00;
static W u64
SetTimer(HANDLE h, u64 id, u32 ms, timerproc f)
{
	struct window *w = window_of(h);

	if (h != NULL && w == NULL)
		return fail(1400);
	if (w == NULL)
		id = ++last_timer;
	set_timer(w, id, ms, f);
	return w == NULL || id != 0 ? id : 1;
}
static W BOOL
KillTimer(HANDLE h, u64 id)
{
	return kill_timer(window_of(h), id);
}

static W HANDLE
SetFocus(HANDLE h)
{
	struct window *w = window_of(h), *was = focused();

	if (h != NULL && w == NULL)
		return fail(1400), NULL;
	if (w != NULL && root_of(w) != active() && !(root_of(w)->style &
	    WS_DISABLED))
		activate(root_of(w));
	set_focus(w);
	return was != NULL && window_of(was->t.h) == was ? was->t.h : NULL;
}
#define H(w)	((w) != NULL ? (w)->t.h : NULL)
static W HANDLE GetFocus(void) { return H(focused()); }
static W HANDLE GetActiveWindow(void) { return H(active()); }
static W HANDLE GetForegroundWindow(void) { return H(active()); }
static W HANDLE
SetActiveWindow(HANDLE h)
{
	struct window *w = window_of(h), *was = active();

	if (w == NULL)
		return NULL;
	activate(w);
	return H(was);
}
static W BOOL SetForegroundWindow(HANDLE h)
{ return window_of(h) != NULL && (SetActiveWindow(h), 1); }

static W HANDLE
SetCapture(HANDLE h)
{
	struct queue *q = my_queue();
	struct window *was = q->capture, *w = window_of(h);

	q->capture = w;
	if (was != NULL && was != w)
		tell(was, 0x215, 0, (i64)h);
	return H(was);
}
static W BOOL
ReleaseCapture(void)
{
	struct queue *q = my_queue();
	struct window *was = q->capture;

	q->capture = NULL;
	if (was != NULL)
		tell(was, 0x215, 0, 0);
	return 1;
}
static W HANDLE GetCapture(void) { return H(my_queue()->capture); }

/* For the controls. */
void
capture(struct window *w)
{
	if (w != NULL)
		SetCapture(w->t.h);
	else
		ReleaseCapture();
}
void
watch_leave(struct window *w)
{
	my_queue()->over = w->t.h;
}

static W BOOL
TrackMouseEvent(const u32 *t)
{
	struct queue *q = my_queue();

	if (t[1] & 2)
		q->over = t[1] & 0x80000000 ? NULL : FIELD(HANDLE, t, 8);
	return 1;
}

int key_down(int vk) { return keys[vk & 255] >> 7; }
static W int GetKeyState(int vk)
{ return (short)((keys[vk & 255] & 0x80) << 8 | (keys[vk & 255] & 1)); }
static W int GetAsyncKeyState(int vk)
{ return (short)((keys[vk & 255] & 0x80) << 8); }
static W BOOL GetKeyboardState(u8 *s) { memcpy(s, keys, 256); return 1; }
static W BOOL SetKeyboardState(const u8 *s) { memcpy(keys, s, 256); return 1; }
static W u32 GetDoubleClickTime(void) { return 500; }

static W u32
MapVirtualKeyW(u32 v, u32 how)
{
	static const u8 none[256];
	u32 i;

	if (how == 0 || how == 4)
		return scan_of(v) & (how == 4 ? 0x1ff : 0xff);
	if (how == 2)
		return upper16(char_of(v, none, 0));
	for (i = 0; i < NELEM(key_table); i++)
		if ((key_table[i].scan & 0xff) == (v & 0xff) &&
		    key_table[i].vk != 0)
			return key_table[i].vk;
	return 0;
}
static W u32 MapVirtualKeyExW(u32 v, u32 how, HANDLE l)
{ return MapVirtualKeyW(v, how); }

static W int
ToUnicode(u32 vk, u32 scan, const u8 *state, wc *out, int n, u32 how)
{
	u32 c = char_of(vk, state, mods_now & M_SECOND);

	if (c == 0 || n < 1)
		return 0;
	out[0] = c;
	if (n > 1)
		out[1] = 0;
	return 1;
}
static W int ToUnicodeEx(u32 vk, u32 scan, const u8 *s, wc *out, int n,
    u32 how, HANDLE l)
{ return ToUnicode(vk, scan, s, out, n, how); }

static W int
VkKeyScanW(wc c)
{
	int i, k;

	for (k = 0; k < 2; k++)
		for (i = 4; i <= 0x38; i++)
			if (layouts[0][k][i - 4] == c && c != ' ')
				return key_table[i].vk | k << 8;
	return c == ' ' ? ' ' : c == '\r' ? 0x0d : -1;
}

static W int
GetKeyNameTextW(int l, wc *out, int n)
{
	static const struct { u16 scan; const wc *name; } names[] = {
		{ 1, u"Esc" }, { 0x0e, u"Backspace" }, { 0x0f, u"Tab" },
		{ 0x1c, u"Enter" }, { 0x1d, u"Ctrl" }, { 0x2a, u"Shift" },
		{ 0x38, u"Alt" }, { 0x39, u"Space" }, { 0x3a, u"Caps Lock" },
		{ 0x147, u"Home" }, { 0x148, u"Up" }, { 0x149, u"Page Up" },
		{ 0x14b, u"Left" }, { 0x14d, u"Right" }, { 0x14f, u"End" },
		{ 0x150, u"Down" }, { 0x151, u"Page Down" },
		{ 0x152, u"Insert" }, { 0x153, u"Delete" },
	};
	u32 scan = l >> 16 & 0x1ff, i;
	wc s[8] = { 0 };
	const wc *from = s;

	for (i = 0; i < NELEM(names); i++)
		if (names[i].scan == scan)
			from = names[i].name;
	if (scan >= 0x3b && scan <= 0x44) {
		s[0] = 'F';
		s[1] = scan == 0x44 ? '1' : '1' + scan - 0x3b;
		s[2] = scan == 0x44 ? '0' : 0;
	} else if (from == s)
		s[0] = MapVirtualKeyW(MapVirtualKeyW(scan, 1), 2);
	for (i = 0; (int)i < n - 1 && from[i]; i++)
		out[i] = from[i];
	if (n > 0)
		out[i] = 0;
	return i;
}

static W HANDLE GetKeyboardLayout(u32 thread)
{ return (HANDLE)(mods_now & M_SECOND ? 0x04190419UL : 0x04090409UL); }
static W int GetKeyboardLayoutList(int n, HANDLE *l)
{
	if (n > 0) l[0] = (HANDLE)0x04090409UL;
	if (n > 1) l[1] = (HANDLE)0x04190419UL;
	return 2;
}

static W BOOL GetCursorPos(POINT *p) { *p = pointer; return 1; }

const struct export msg_exports[] = {
	F(SetWindowsHookExW), F(UnhookWindowsHookEx), F(CallNextHookEx),
	F(CallMsgFilterW), F(GetMessageA), F(GetMessageW), F(PeekMessageA), F(PeekMessageW),
	F(TranslateMessage), F(DispatchMessageA), F(DispatchMessageW),
	F(SendMessageA), F(SendMessageW), F(PostMessageW),
	{ "PostMessageA", PostMessageW }, F(SendNotifyMessageW),
	{ "SendNotifyMessageA", SendNotifyMessageW }, F(SendMessageTimeoutW),
	{ "SendMessageTimeoutA", SendMessageTimeoutW },
	F(PostThreadMessageW), { "PostThreadMessageA", PostThreadMessageW },
	F(PostQuitMessage), F(ReplyMessage), F(InSendMessage),
	F(InSendMessageEx), F(GetMessagePos), F(GetMessageTime),
	F(GetMessageExtraInfo), F(SetMessageExtraInfo), F(WaitMessage),
	F(MsgWaitForMultipleObjects), F(MsgWaitForMultipleObjectsEx),
	F(GetQueueStatus), F(GetInputState), F(SetTimer), F(KillTimer),
	F(SetFocus), F(GetFocus), F(GetActiveWindow), F(GetForegroundWindow),
	F(SetActiveWindow), F(SetForegroundWindow), F(SetCapture),
	F(ReleaseCapture), F(GetCapture), F(TrackMouseEvent),
	{ "_TrackMouseEvent", TrackMouseEvent }, F(GetKeyState),
	F(GetAsyncKeyState), F(GetKeyboardState), F(SetKeyboardState),
	F(GetDoubleClickTime), F(MapVirtualKeyW),
	{ "MapVirtualKeyA", MapVirtualKeyW }, F(MapVirtualKeyExW),
	{ "MapVirtualKeyExA", MapVirtualKeyExW }, F(ToUnicode), F(ToUnicodeEx),
	F(VkKeyScanW), { "VkKeyScanA", VkKeyScanW }, F(GetKeyNameTextW),
	F(GetKeyboardLayout), F(GetKeyboardLayoutList), F(GetCursorPos),
	F(CreateCaret),
	F(DestroyCaret), F(SetCaretPos), F(GetCaretPos), F(ShowCaret),
	F(HideCaret), F(GetCaretBlinkTime),
	END
};
