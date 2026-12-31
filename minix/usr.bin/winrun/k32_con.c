/*
 * kernel32: the console.  It is the terminal; a colour is an escape sequence,
 * a keystroke is what the terminal sent for it.
 */
#include "winrun.h"
#include <sys/ioctl.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#define IN_PROCESSED	1
#define IN_LINE		2
#define IN_ECHO		4

static struct termios saved;
static int have_saved;
static u32 codepage = 65001, out_codepage = 65001;
static u16 colours = 7;
static wc title[256];

/* The terminal as we found it: at the end, and for a child. */
void
restore_console(void)
{
	if (have_saved) {
		tcsetattr(0, TCSADRAIN, &saved);
		have_saved = 0;
	}
	if (colours != 7 && isatty(1)) {
		(void)write(1, "\033[0m", 4);
		colours = 7;
	}
}

static struct object *
console(HANDLE h)
{
	struct object *o = object_of(h, H_FILE);

	if (o != NULL && !isatty(o->fd)) {
		fail(ERROR_INVALID_HANDLE);
		return NULL;
	}
	return o;
}

static W HANDLE
GetStdHandle(u32 which)
{
	if (which < (u32)-12 || which > (u32)-10) {
		last_error = ERROR_INVALID_HANDLE;
		return INVALID;
	}
	return handle_of_fd(-(int)which - 10);
}

static W BOOL
SetStdHandle(u32 which, HANDLE h)
{
	int fd = fd_of(h), std = -(int)which - 10;

	if (fd < 0 || std < 0 || std > 2)
		return 0;
	(void)handle_of_fd(std);
	return fd == std || dup2(fd, std) >= 0 || fail_errno();
}

static u32
mode_of(struct object *o)
{
	/* The top bit: the program has set it. */
	return o->console_mode & 0x80000000 ? o->console_mode & 0x7fffffff :
	    o->fd == 0 ? 0x1f7 : 7;
}

static W BOOL
GetConsoleMode(HANDLE h, u32 *mode)
{
	struct object *o = console(h);

	if (o == NULL)
		return 0;
	*mode = mode_of(o);
	return 1;
}

static void
set_terminal(int fd, u32 mode)
{
	struct termios t;

	if (tcgetattr(fd, &t) != 0)
		return;
	if (!have_saved && fd == 0)
		saved = t, have_saved = 1;
	if (mode & IN_LINE)
		t.c_lflag |= ICANON;
	else {
		t.c_lflag &= ~ICANON;
		t.c_cc[VMIN] = 1;
		t.c_cc[VTIME] = 0;
	}
	t.c_lflag = mode & IN_ECHO ? t.c_lflag | ECHO : t.c_lflag & ~ECHO;
	t.c_lflag = mode & IN_PROCESSED ? t.c_lflag | ISIG :
	    t.c_lflag & ~ISIG;
	tcsetattr(fd, TCSADRAIN, &t);
}

static W BOOL
SetConsoleMode(HANDLE h, u32 mode)
{
	struct object *o = console(h);

	if (o == NULL)
		return 0;
	if (o->fd == 0)
		set_terminal(o->fd, mode);
	o->console_mode = mode | 0x80000000;
	return 1;
}

static W BOOL
WriteConsoleW(HANDLE h, const wc *s, u32 n, u32 *put, void *r)
{
	struct object *o = console(h);
	size_t len, done = 0;
	ssize_t k;
	char *b;

	if (o == NULL)
		return 0;
	len = to8(s, n, NULL, 0);
	if ((b = malloc(len + 1)) == NULL)
		die("out of memory");
	to8(s, n, b, len);
	while (done < len && (k = write(o->fd, b + done, len - done)) > 0)
		done += k;
	free(b);
	if (put != NULL)
		*put = done == len ? n : 0;
	return done == len || fail_errno();
}

static W BOOL
WriteConsoleA(HANDLE h, const char *s, u32 n, u32 *put, void *r)
{
	struct object *o = console(h);
	ssize_t k;

	if (o == NULL)
		return 0;
	k = write(o->fd, s, n);
	if (put != NULL)
		*put = k < 0 ? 0 : k;
	return k >= 0 || fail_errno();
}

/* One character's worth of bytes, so that a buffer never splits one. */
static W BOOL
ReadConsoleW(HANDLE h, wc *buf, u32 room, u32 *got, void *control)
{
	struct object *o = console(h);
	u32 n = 0;
	u8 b[4];

	if (o == NULL)
		return 0;
	while (n + 2 < room) {
		int k = 1, more;

		if (read(o->fd, b, 1) != 1)
			break;
		more = b[0] >= 0xf0 ? 3 : b[0] >= 0xe0 ? 2 : b[0] >= 0xc0;
		while (more-- > 0 && read(o->fd, b + k, 1) == 1)
			k++;
		if (b[0] == '\n' && (mode_of(o) & IN_LINE))
			buf[n++] = '\r';
		n += to16((char *)b, k, buf + n, room - n);
		if (b[0] == '\n' || !(mode_of(o) & IN_LINE))
			break;
	}
	*got = n;
	return 1;
}

static W BOOL
ReadConsoleA(HANDLE h, char *buf, u32 room, u32 *got, void *control)
{
	struct object *o = console(h);
	ssize_t k;

	if (o == NULL)
		return 0;
	if ((k = read(o->fd, buf, room)) < 0)
		return fail_errno();
	*got = k;
	return 1;
}

/* What was typed while the terminal was asked something, see ask_cursor(). */
static u8 early[4096];
static size_t first, last;

static int
more_bytes(int fd, int ms)
{
	struct pollfd p = { fd, POLLIN, 0 };

	return first < last || poll(&p, 1, ms) > 0;
}

static int
next_byte(int fd, u8 *b)
{
	if (first < last) {
		*b = early[first++];
		return 1;
	}
	return read(fd, b, 1) == 1;
}

/* INPUT_RECORD, 20 bytes: a type and, for a key, KEY_EVENT_RECORD. */
static BOOL
read_key(int fd, u8 *rec)
{
	static const struct { char last; u16 key; } keys[] = {
		{ 'A', 0x26 }, { 'B', 0x28 }, { 'C', 0x27 }, { 'D', 0x25 },
		{ 'H', 0x24 }, { 'F', 0x23 },
	};
	u8 b[8] = { 0 };
	wc ch[2] = { 0, 0 };
	u16 key = 0;
	u32 state = 0;
	size_t i;
	int k = 1, more;

	if (!next_byte(fd, b))
		return 0;
	if (b[0] == 27 && more_bytes(fd, 30)) {
		while (k < 7 && more_bytes(fd, 30) && next_byte(fd, b + k))
			if (k++ > 1 && b[k - 1] >= 0x40)
				break;
		for (i = 0; i < NELEM(keys); i++)
			if (b[k - 1] == (u8)keys[i].last)
				key = keys[i].key;
		if (b[k - 1] == '~')
			key = b[2] == '3' ? 0x2e : b[2] == '5' ? 0x21 :
			    b[2] == '6' ? 0x22 : b[2] == '1' ? 0x24 : 0x23;
		state = 0x100;			/* ENHANCED_KEY */
	} else {
		more = b[0] >= 0xf0 ? 3 : b[0] >= 0xe0 ? 2 : b[0] >= 0xc0;
		while (more-- > 0 && next_byte(fd, b + k))
			k++;
		to16((char *)b, k, ch, 2);
		if (ch[0] == '\n')
			ch[0] = '\r';
		if (ch[0] == 127)
			ch[0] = 8;
		key = ch[0] == 27 || ch[0] == 8 || ch[0] == 9 ||
		    ch[0] == '\r' || ch[0] == ' ' ? ch[0] :
		    ch[0] < 0x80 ? upper16(ch[0]) : 0;
		if (ch[0] < 32 && key == 0)
			state = 8;		/* LEFT_CTRL_PRESSED */
		if (ch[0] > 0 && ch[0] < 27 && ch[0] != 8 && ch[0] != 9 &&
		    ch[0] != '\r')
			key = ch[0] + 64, state = 8;
	}
	memset(rec, 0, 20);
	FIELD(u16, rec, 0) = 1;
	FIELD(u32, rec, 4) = 1;
	FIELD(u16, rec, 8) = 1;
	FIELD(u16, rec, 10) = key;
	FIELD(u16, rec, 14) = ch[0];
	FIELD(u32, rec, 16) = state;
	return 1;
}

/* A key that was looked at and not taken yet. */
static u8 next_key[20];
static int have_key;

int
key_waits(void)
{
	return have_key || first < last;
}

/* Have a key in next_key; without wait, only if one was pressed. */
static BOOL
get_key(HANDLE h, int wait)
{
	struct object *o = console(h);

	if (o == NULL)
		return 0;
	if (have_key)
		return 1;
	if (mode_of(o) & (IN_LINE | IN_ECHO))
		set_terminal(o->fd, mode_of(o) & ~(IN_LINE | IN_ECHO));
	last_error = 0;
	if (!wait && !more_bytes(o->fd, 0))
		return 0;
	if (!read_key(o->fd, next_key))
		return fail_errno();
	return have_key = 1;
}

static BOOL
input(HANDLE h, u8 *rec, u32 room, u32 *got, int wait)
{
	*got = 0;
	if (room == 0)
		return fail(ERROR_INVALID_PARAMETER);
	if (!get_key(h, wait))
		return !wait && last_error == 0;
	memcpy(rec, next_key, sizeof(next_key));
	*got = 1;
	return 1;
}

static W BOOL
ReadConsoleInputW(HANDLE h, u8 *rec, u32 room, u32 *got)
{
	BOOL r = input(h, rec, room, got, 1);

	have_key = 0;
	return r;
}
static W BOOL PeekConsoleInputW(HANDLE h, u8 *rec, u32 room, u32 *got)
{ return input(h, rec, room, got, 0); }

static W BOOL
GetNumberOfConsoleInputEvents(HANDLE h, u32 *n)
{
	*n = get_key(h, 0);
	return *n || last_error == 0;
}

static W BOOL
FlushConsoleInputBuffer(HANDLE h)
{
	have_key = 0;
	first = last = 0;
	return console(h) != NULL && tcflush(0, TCIFLUSH) == 0;
}

/*
 * Where the cursor is, only the terminal knows: ESC[6n makes it type
 * ESC[row;columnR.  One that does not answer is asked no more, and the
 * position is then a made-up one that SetConsoleCursorPosition() ignores.
 */
static u32 cursor;
static int silent;

static void
ask_cursor(int fd)
{
	struct termios t, raw;
	unsigned row, column;
	u8 *e;
	size_t i;

	if (silent || !isatty(0) || tcgetattr(0, &t) != 0)
		return;
	raw = t;
	raw.c_lflag &= ~(ICANON | ECHO);
	raw.c_cc[VMIN] = 1;
	raw.c_cc[VTIME] = 0;
	tcsetattr(0, TCSADRAIN, &raw);
	(void)write(fd, "\033[6n", 4);
	memmove(early, early + first, last -= first);
	first = 0;
	/* The answer comes after what was typed before it: keep that. */
	for (silent = 1; silent && last < sizeof(early) - 1; ) {
		struct pollfd p = { 0, POLLIN, 0 };

		if (poll(&p, 1, 500) <= 0 || read(0, early + last, 1) != 1)
			break;
		early[++last] = '\0';
		if (early[last - 1] != 'R')
			continue;
		for (i = last; i > 0 && early[i - 1] != '\033'; i--)
			;
		if (i == 0)
			continue;
		e = early + i - 1;
		if (sscanf((char *)e, "\033[%u;%uR", &row, &column) == 2) {
			cursor = (row - 1) << 16 | ((column - 1) & 0xffff);
			last = e - early;
			silent = 0;
		}
	}
	tcsetattr(0, TCSADRAIN, &t);
}

/* CONSOLE_SCREEN_BUFFER_INFO */
static W BOOL
GetConsoleScreenBufferInfo(HANDLE h, u16 *i)
{
	struct object *o = console(h);
	struct winsize w = { 0, 0, 0, 0 };

	if (o == NULL)
		return 0;
	(void)ioctl(o->fd, TIOCGWINSZ, &w);
	if (w.ws_col == 0)
		w.ws_col = 80;
	if (w.ws_row == 0)
		w.ws_row = 25;
	memset(i, 0, 22);
	i[0] = i[9] = w.ws_col;
	i[1] = i[10] = w.ws_row;
	ask_cursor(o->fd);
	i[2] = cursor;
	i[3] = cursor >> 16;
	i[4] = colours;
	i[7] = w.ws_col - 1;
	i[8] = w.ws_row - 1;
	return 1;
}

static BOOL
escape(HANDLE h, const char *fmt, int a, int b)
{
	struct object *o = console(h);

	return o != NULL && dprintf(o->fd, fmt, a, b) >= 0;
}

static W BOOL
SetConsoleTextAttribute(HANDLE h, u16 a)
{
	/* Windows counts blue, green, red from the low bit; ANSI the reverse. */
	static const u8 ansi[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };

	if (console(h) == NULL)
		return 0;
	if (a == 7)
		escape(h, "\033[0m", 0, 0);
	else {
		escape(h, "\033[0;%d;%dm", (a & 8 ? 90 : 30) + ansi[a & 7],
		    (a & 0x80 ? 100 : 40) + ansi[a >> 4 & 7]);
		if ((a & 0xf0) == 0)
			escape(h, "\033[49m", 0, 0);
	}
	colours = a;
	return 1;
}

static W BOOL
SetConsoleCursorPosition(HANDLE h, u32 xy)
{
	if (silent && xy == cursor)
		return console(h) != NULL;
	return escape(h, "\033[%d;%dH", (xy >> 16) + 1, (xy & 0xffff) + 1);
}
static W BOOL GetConsoleCursorInfo(HANDLE h, u32 *i)
{ i[0] = 25; i[1] = 1; return console(h) != NULL; }
static W BOOL SetConsoleCursorInfo(HANDLE h, const u32 *i)
{ return escape(h, i[1] ? "\033[?25h" : "\033[?25l", 0, 0); }
/*
 * Fill n cells from xy on with one character.  What it is used for is
 * clearing: the rest of the line, the rest of the screen, all of it.
 */
static W BOOL
FillConsoleOutputCharacterW(HANDLE h, wc c, u32 n, u32 xy, u32 *done)
{
	u16 i[11];
	u32 x = xy & 0xffff, y = xy >> 16, k;

	if (!GetConsoleScreenBufferInfo(h, i))
		return 0;
	escape(h, "\0337", 0, 0);
	if (!silent || xy != cursor)	/* silent: wherever it really is */
		escape(h, "\033[%d;%dH", y + 1, x + 1);
	if (c == ' ' && y < i[1] && n >= (u32)i[0] * (i[1] - y) - x)
		escape(h, "\033[J", 0, 0);
	else if (c == ' ' && n == (u32)i[0] - x)
		escape(h, "\033[K", 0, 0);
	else
		for (k = 0; k < n && k < (u32)i[0] * i[1]; k++)
			WriteConsoleW(h, &c, 1, NULL, NULL);
	escape(h, "\0338", 0, 0);
	*done = n;
	return 1;
}
static W BOOL FillConsoleOutputCharacterA(HANDLE h, char c, u32 n, u32 xy, u32 *done)
{ return FillConsoleOutputCharacterW(h, (u8)c, n, xy, done); }
static W BOOL FillConsoleOutputAttribute(HANDLE h, u16 a, u32 n, u32 xy, u32 *done)
{ *done = n; return console(h) != NULL; }
static W u32 GetConsoleCP(void) { return codepage; }
static W u32 GetConsoleOutputCP(void) { return out_codepage; }

/* The terminal speaks UTF-8.  Another page would need conversion: refuse. */
static W BOOL
SetConsoleCP(u32 cp)
{
	return cp == 65001 || fail(ERROR_INVALID_PARAMETER);
}

static W HANDLE GetConsoleWindow(void) { return NULL; }
/* The controlling terminal is inherited. There is no Windows console
 * object to borrow from a different process. */
static W BOOL
AttachConsole(u32 pid)
{
	if (isatty(0) || isatty(1) || isatty(2))
		return fail(ERROR_ACCESS_DENIED);
	return fail(ERROR_INVALID_HANDLE);
}

static W BOOL AllocConsole(void) { return fail(ERROR_ACCESS_DENIED); }
static W BOOL FreeConsole(void) { return 1; }

static W BOOL
SetConsoleTitleW(const wc *t)
{
	size_t n = len16(t);

	if (n > NELEM(title) - 1)
		n = NELEM(title) - 1;
	memcpy(title, t, n * 2);
	title[n] = 0;
	return 1;
}

static W BOOL
SetConsoleTitleA(const char *t)
{
	wc *w = dup16(t);
	BOOL r = SetConsoleTitleW(w);

	free(w);
	return r;
}

static W u32
GetConsoleTitleA(char *buf, u32 room)
{
	char *t = dup8(title);
	u32 n = strlen(t);

	if (room > 0)
		strlcpy(buf, t, room);
	free(t);
	return n;
}

/* ---- Ctrl-C ---- */

typedef W BOOL (*ctrl_handler)(u32);
static ctrl_handler handlers[16];
static int n_handlers, ignore_c;

static void
interrupted(int sig)
{
	int i;

	for (i = n_handlers - 1; i >= 0; i--)
		if (handlers[i](sig == SIGINT ? 0 : 2))
			return;
	restore_console();
	signal(sig, SIG_DFL);
	raise(sig);
}

static W BOOL
SetConsoleCtrlHandler(ctrl_handler f, BOOL add)
{
	int i;

	if (f == NULL)
		ignore_c = add;
	else if (add) {
		if (n_handlers == NELEM(handlers))
			return fail(ERROR_NOT_ENOUGH_MEMORY);
		handlers[n_handlers++] = f;
	} else {
		for (i = n_handlers - 1; i >= 0 && handlers[i] != f; i--)
			;
		if (i < 0)
			return fail(ERROR_INVALID_PARAMETER);
		memmove(handlers + i, handlers + i + 1,
		    (--n_handlers - i) * sizeof(handlers[0]));
	}
	signal(SIGINT, ignore_c ? SIG_IGN : n_handlers ? interrupted : SIG_DFL);
	signal(SIGHUP, n_handlers ? interrupted : SIG_DFL);
	return 1;
}

static W BOOL
GenerateConsoleCtrlEvent(u32 event, u32 group)
{
	return kill(group == 0 ? 0 : (pid_t)group, SIGINT) == 0 ||
	    fail_errno();
}

/* The terminal is a byte stream. It has no readable screen buffer. */
static W BOOL
ReadConsoleOutputCharacterA(HANDLE h, char *text, u32 count, u32 xy, u32 *done)
{
	if (!done || (!text && count))
		return fail(ERROR_INVALID_PARAMETER);
	*done = 0;
	return fail(fd_of(h) < 0 ? ERROR_INVALID_HANDLE : ERROR_NOT_SUPPORTED);
}

const struct export con_exports[] = {
	F(ReadConsoleOutputCharacterA),
	F(GetStdHandle), F(SetStdHandle), F(GetConsoleMode), F(SetConsoleMode),
	F(WriteConsoleW), F(WriteConsoleA), F(ReadConsoleW), F(ReadConsoleA),
	F(ReadConsoleInputW), { "ReadConsoleInputA", ReadConsoleInputW },
	F(PeekConsoleInputW), { "PeekConsoleInputA", PeekConsoleInputW },
	F(FillConsoleOutputCharacterA), F(FillConsoleOutputCharacterW),
	F(FillConsoleOutputAttribute), F(GetNumberOfConsoleInputEvents), F(FlushConsoleInputBuffer),
	F(GetConsoleScreenBufferInfo), F(SetConsoleTextAttribute),
	F(SetConsoleCursorPosition), F(GetConsoleCursorInfo),
	F(SetConsoleCursorInfo), F(GetConsoleCP), F(GetConsoleOutputCP),
	F(SetConsoleCP), { "SetConsoleOutputCP", SetConsoleCP },
	F(GetConsoleWindow), F(AttachConsole), F(AllocConsole), F(FreeConsole),
	F(SetConsoleTitleW), F(SetConsoleTitleA), F(GetConsoleTitleA),
	F(SetConsoleCtrlHandler), F(GenerateConsoleCtrlEvent),
	END
};
