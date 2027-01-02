/*
 * The way to the display server (minix/rust/displayd): the protocol of
 * minix/rust/proto/src/lib.rs, spoken from C.
 *
 * A thread of our own reads what the server says and puts it into the queue
 * of the window's thread.  A window on the desktop is one surface with two
 * buffers; it is drawn into a bitmap that stays here, and what has changed is
 * copied to whichever buffer the server has done with.  So a server that has
 * fallen and come back costs nothing: the surfaces are made anew.
 */
#include "gui.h"
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SOCKET		"/var/run/display"
/* Clipboard events start at minor 4, live scale changes at 5.
 * Do not advertise either capability until we handle the events. */
#define DISPLAY_MAJOR 1
#define DISPLAY_MINOR 3
#define XRGB8888	0x34325258

enum { HELLO = 1, CREATE_SURFACE, DESTROY_SURFACE, CREATE_BUFFER,
    DESTROY_BUFFER, DAMAGE, COMMIT, TITLE, LIMITS, PONG };
enum { WELCOME = 0x81, ERROR, RESIZE, RELEASED, SHOWN, FOCUS, POINTER_MOVE,
    POINTER_LEAVE, BUTTON, WHEEL, KEY, PING, CLOSE, BYE };

struct packet {
	u16 kind, zero;
	u32 id;
	u64 time;
	int a[4];
};
_Static_assert(sizeof(struct packet) == 32, "the protocol says so");

struct buffer {
	u32 id;
	int w, h, fd, busy;
	u32 *at;
	RECT stale;		/* what has changed since it was filled */
};
struct surface {
	u32 id;
	struct bitmap *bm;
	struct buffer buf[2];
	RECT damage;		/* what the server has not been shown */
	int open;		/* the server knows of it */
	int waiting;		/* a commit is not on the screen yet */
	u32 serial;		/* of the size it has asked for */
	int w, h;		/* and that size */
	int limits[4];
	u32 cursor;
	HANDLE image;
	RECT pointer;
};

int screen_w = 1024, screen_h = 768;
static int sock = -1, minor, server_minor;
static u32 last_id, ping;	/* ping: not answered yet, plus one */
static int gone;		/* for good */

/* ---- the wire ---- */

static void
say(const struct packet *p, int fd)
{
	struct iovec v = { __UNCONST(p), sizeof(*p) };
	union { struct cmsghdr h; char room[CMSG_SPACE(sizeof(int))]; } c;
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };
	ssize_t n;

	if (sock < 0)
		return;
	if (fd >= 0) {
		memset(&c, 0, sizeof(c));
		m.msg_control = &c;
		m.msg_controllen = CMSG_SPACE(sizeof(int));
		c.h.cmsg_level = SOL_SOCKET;
		c.h.cmsg_type = SCM_RIGHTS;
		c.h.cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(&c.h), &fd, sizeof(fd));
	}
	/* A failure is the reader's to find, who will do all of it again. */
	while (v.iov_len > 0) {
		if ((n = sendmsg(sock, &m, MSG_NOSIGNAL)) <= 0) {
			if (n < 0 && errno == EINTR)
				continue;
			return;
		}
		v.iov_base = (char *)v.iov_base + n;
		v.iov_len -= n;
		m.msg_control = NULL;
		m.msg_controllen = 0;
	}
}

#define SAY(kind, id, time, ...) \
	say(&(struct packet){ kind, 0, id, time, { __VA_ARGS__ } }, -1)

static int
hear(int s, struct packet *p)
{
	size_t have = 0;
	ssize_t n;

	while (have < sizeof(*p)) {
		n = read(s, (char *)p + have, sizeof(*p) - have);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return 0;
		have += n;
	}
	return 1;
}

static int
dial(void)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	const char *path = getenv("MEECHO_DISPLAY");
	struct packet p;
	int s;

	strlcpy(a.sun_path, path != NULL ? path : SOCKET, sizeof(a.sun_path));
	if ((s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)) < 0)
		return 0;
	if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
		close(s);
		return 0;
	}
	sock = s;
	SAY(HELLO, 'M' | 'E' << 8 | 'E' << 16 | 'C' << 24, 0,
	    DISPLAY_MAJOR, DISPLAY_MINOR);
	if (!hear(s, &p) || p.kind != WELCOME || p.a[0] != DISPLAY_MAJOR ||
	    p.a[1] < 0 || p.a[2] <= 0 || p.a[3] <= 0) {
		close(s);
		sock = -1;
		return 0;
	}
	server_minor = p.a[1];
	minor = MIN(DISPLAY_MINOR, server_minor);
	screen_w = p.a[2];
	screen_h = p.a[3];
	return 1;
}

/* ---- buffers ---- */

static void
drop_buffer(struct buffer *b)
{
	if (b->at == NULL)
		return;
	SAY(DESTROY_BUFFER, b->id, 0, 0);
	munmap(b->at, (size_t)b->w * b->h * 4);
	close(b->fd);
	b->at = NULL;
	b->busy = 0;
}

static void
tell_buffer(struct buffer *b)
{
	say(&(struct packet){ CREATE_BUFFER, 0, b->id, 0,
	    { b->w, b->h, b->w * 4, XRGB8888 } }, b->fd);
}

static void
make_buffer(struct buffer *b, int w, int h)
{
	size_t n = (size_t)w * h * 4;

	drop_buffer(b);
	b->id = ++last_id;
	b->w = w;
	b->h = h;
	b->fd = memfd_create("winrun", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	if (b->fd < 0 || ftruncate(b->fd, n) != 0 ||
	    fcntl(b->fd, F_ADD_SEALS, F_SEAL_SHRINK) != 0 ||
	    (b->at = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, b->fd,
	    0)) == MAP_FAILED)
		die("no memory for a window of %dx%d: %s", w, h,
		    strerror(errno));
	b->stale = (RECT){ 0, 0, w, h };
	tell_buffer(b);
}

struct bitmap *
shown_bitmap(struct window *root)
{
	return root->surface != NULL ? root->surface->bm : NULL;
}

void
damaged(struct window *w, const RECT *r)
{
	struct surface *s;

	if (w == NULL || empty(r) || (s = root_of(w)->surface) == NULL)
		return;
	join(&s->damage, r);
}

static void
commit(struct surface *s)
{
	struct buffer *b;
	RECT all = { 0, 0, s->bm->w, s->bm->h }, r;
	int i, y;

	cross(&r, &s->damage, &all);
	for (i = 0; i < 2; i++)
		if (s->buf[i].at == NULL || !s->buf[i].busy)
			break;
	if (i == 2)
		return;			/* RELEASED brings us back */
	b = &s->buf[i];
	if (b->at == NULL || b->w != s->bm->w || b->h != s->bm->h)
		make_buffer(b, s->bm->w, s->bm->h);
	join(&s->buf[0].stale, &r);
	join(&s->buf[1].stale, &r);
	if (cross(&b->stale, &b->stale, &all))
		for (y = b->stale.top; y < b->stale.bottom; y++)
			memcpy(b->at + (size_t)y * b->w + b->stale.left,
			    (u32 *)(s->bm->bits + y * s->bm->stride) +
			    b->stale.left,
			    (b->stale.right - b->stale.left) * 4);
	b->stale = (RECT){ 0, 0, 0, 0 };
	if (s->image && server_minor >= 7) {
		paint_cursor(s->image, &s->pointer, b->at, b->w, b->h);
		/* Restore the original pixels on reuse, even without a move. */
		b->stale = s->pointer;
	}
	SAY(DAMAGE, s->id, 0, r.left, r.top, r.right - r.left,
	    r.bottom - r.top);
	SAY(COMMIT, s->id, 0, b->id, s->serial);
	b->busy = 1;
	s->waiting = 1;
	s->damage = (RECT){ 0, 0, 0, 0 };
}

/* Show what has been drawn; not before the last one is on the screen. */
void
present(int now_)
{
	struct window *w;

	for (w = desktop->child; w != NULL; w = w->next)
		if (w->surface != NULL && w->surface->open &&
		    !empty(&w->surface->damage) &&
		    (now_ || !w->surface->waiting))
			commit(w->surface);
}

/* ---- surfaces ---- */

void
title_surface(struct window *w)
{
	struct packet p = { .kind = TITLE };
	struct surface *s = w->surface;
	char *t;
	u32 at, n;

	if (s == NULL || !s->open || minor < 1)
		return;
	t = dup8(w->text != NULL ? w->text : u"");
	n = strlen(t);
	if (n > 256)
		for (n = 256; (t[n] & 0xc0) == 0x80; n--)
			;
	p.id = s->id;
	for (at = 0; at < n || at == 0; at += 16) {
		p.time = at | (u64)n << 32;
		memset(p.a, 0, 16);
		memcpy(p.a, t + at, MIN(16, n - at));
		say(&p, -1);
	}
	free(t);
}

static void
tell_limits(struct surface *s)
{
	if (minor >= 1)
		SAY(LIMITS, s->id, 0, s->limits[0], s->limits[1],
		    s->limits[2], s->limits[3]);
}

void
limit_surface(struct window *w, int min_w, int min_h, int max_w, int max_h)
{
	struct surface *s = w->surface;
	int l[4] = { min_w, min_h, max_w, max_h };

	if (s == NULL || memcmp(l, s->limits, sizeof(l)) == 0)
		return;
	memcpy(s->limits, l, sizeof(l));
	if (s->open)
		tell_limits(s);
}

/* This outgoing request adds no new events: still accept only 1.3 input. */
void
cursor_surface(struct window *w, u32 shape, HANDLE image, POINT at)
{
	struct surface *s = w->surface;
	RECT r = { 0, 0, 0, 0 };

	if (!s)
		return;
	if (image && !cursor_rect(image, at, &r))
		return;
	if (s->image != image || memcmp(&s->pointer, &r, sizeof(r))) {
		if (s->image)
			damaged(w, &s->pointer);
		if (image)
			damaged(w, &r);
		s->image = image;
		s->pointer = r;
	}
	if (shape == s->cursor)
		return;
	s->cursor = shape;
	if (s->open && server_minor >= 7)
		SAY(0x15, s->id, 0, shape);
}

static void
tell_surface(struct window *w)
{
	struct surface *s = w->surface;

	SAY(CREATE_SURFACE, s->id, 0, s->bm->w, s->bm->h);
	s->open = 1;
	if (server_minor >= 7 && s->cursor)
		SAY(0x15, s->id, 0, s->cursor);
	title_surface(w);
	tell_limits(s);
	s->damage = (RECT){ 0, 0, s->bm->w, s->bm->h };
}

/* A window has a bitmap as soon as it can be drawn on, and a surface when
 * it is shown. */
void
open_surface(struct window *w)
{
	struct surface *s = w->surface;

	if (s == NULL) {
		if ((s = w->surface = calloc(1, sizeof(*s))) == NULL)
			die("out of memory");
		size_surface(w);
	}
	if ((w->style & WS_VISIBLE) && !s->open && connect_display()) {
		s->id = ++last_id;
		s->waiting = 0;
		s->serial = 0;
		tell_surface(w);
	}
}

/* Hidden: the server knows no such thing, so it is as if it were closed. */
void
close_surface(struct window *w)
{
	struct surface *s = w->surface;
	int i;

	if (s == NULL)
		return;
	if (s->open)
		SAY(DESTROY_SURFACE, s->id, 0, 0);
	for (i = 0; i < 2; i++)
		drop_buffer(&s->buf[i]);
	s->open = 0;
	if (w->dying) {
		if (s->bm != NULL)
			free_bitmap(s->bm);
		free(s);
		w->surface = NULL;
		layout++;
	}
}

/* The window has another size: keep what fits. */
void
size_surface(struct window *w)
{
	struct surface *s = w->surface;
	int wide = MAX(1, w->r.right - w->r.left);
	int high = MAX(1, w->r.bottom - w->r.top), y;
	struct bitmap *n;

	if (s == NULL || (s->bm != NULL && s->bm->w == wide &&
	    s->bm->h == high))
		return;
	if ((n = new_bitmap(wide, high, 32)) == NULL)
		die("no memory for a window of %dx%d", wide, high);
	if (s->bm != NULL) {
		for (y = 0; y < MIN(high, s->bm->h); y++)
			memcpy(n->bits + y * n->stride,
			    s->bm->bits + y * s->bm->stride,
			    MIN(wide, s->bm->w) * 4);
		free_bitmap(s->bm);
	}
	s->bm = n;
	s->damage = (RECT){ 0, 0, wide, high };
	layout++;
}

/* ---- the reader ---- */

/* Whoever asks whether the program lives hears of it when it next looks. */
void
pong(void)
{
	if (ping != 0)
		SAY(PONG, ping - 1, 0, 0);
	ping = 0;
}

static struct window *
window_by(u32 id)
{
	struct window *w;

	for (w = desktop->child; w != NULL; w = w->next)
		if (w->surface != NULL && w->surface->open &&
		    w->surface->id == id)
			return w;
	return NULL;
}

static void
heard(const struct packet *p)
{
	struct window *w, *o;
	struct input in = { .time = ticks(),
	    .x = p->a[0] >> 8, .y = p->a[1] >> 8 };
	int i;
	LOCKED;

	w = window_by(p->id);
	switch (p->kind) {
	case RELEASED:
		for (o = desktop->child; o != NULL; o = o->next)
			for (i = 0; o->surface != NULL && i < 2; i++)
				if (o->surface->buf[i].at != NULL &&
				    o->surface->buf[i].id == p->id)
					o->surface->buf[i].busy = 0;
		present(0);
		return;
	case PING:
		ping = p->id + 1;
		for (o = desktop->child; o != NULL; o = o->next)
			if (o->surface != NULL && o->surface->open &&
			    !asleep(o->q))
				break;
		if (o == NULL)
			pong();
		return;
	case ERROR:
		die("the display server refuses: fault %d, object %u",
		    p->a[0], p->id);
	case BYE:
		gone = 1;
		return;
	}
	if (w == NULL)
		return;
	switch (p->kind) {
	case SHOWN:
		w->surface->waiting = 0;
		present(0);
		return;
	case RESIZE:
		w->surface->serial = p->a[2];
		in.kind = IN_SIZE;
		in.x = p->a[0];
		in.y = p->a[1];
		break;
	case FOCUS:
		in.kind = IN_FOCUS;
		in.on = p->a[0];
		in.mods = p->a[1];
		break;
	case POINTER_MOVE: in.kind = IN_MOVE; break;
	case POINTER_LEAVE: in.kind = IN_LEAVE; break;
	case BUTTON:
		in.kind = IN_BUTTON;
		in.code = p->a[0];
		in.on = p->a[1];
		in.x = p->a[2] >> 8;
		in.y = p->a[3] >> 8;
		break;
	case WHEEL:
		in.kind = IN_WHEEL;
		in.x = p->a[0];
		in.y = p->a[1];
		break;
	case KEY:
		in.kind = IN_KEY;
		in.code = p->a[0];
		in.on = p->a[1];
		in.mods = p->a[2];
		break;
	case CLOSE: in.kind = IN_CLOSE; break;
	default: return;
	}
	put_input(w, &in);
}

/* The server has fallen: give it ten seconds, and all windows again. */
static int
reconnect(void)
{
	struct window *w;
	int i, tries;

	for (tries = 0; tries < 100; tries++) {
		usleep(100000);
		LOCKED;
		if (sock >= 0)
			close(sock);
		sock = -1;
		if (!dial())
			continue;
		ping = 0;
		for (w = desktop->child; w != NULL; w = w->next) {
			struct surface *s = w->surface;
			struct input in = { .kind = IN_FOCUS };

			if (s == NULL || !s->open)
				continue;
			for (i = 0; i < 2; i++) {
				s->buf[i].busy = 0;
				if (s->buf[i].at != NULL)
					tell_buffer(&s->buf[i]);
			}
			s->waiting = 0;
			s->serial = 0;
			tell_surface(w);
			put_input(w, &in);
		}
		present(0);
		return 1;
	}
	return 0;
}

static void *
reader(void *arg)
{
	struct packet p;

	me = arg;
	for (;;) {
		while (hear(sock, &p))
			heard(&p);
		if (gone || !reconnect())
			leave(1);
	}
}

int
connect_display(void)
{
	static int tried;
	static struct thread it = { .id = 0xfffffffe };
	static u8 block[0x2000];
	pthread_t t;
	pthread_attr_t a;

	if (sock >= 0 || tried)
		return sock >= 0;
	tried = 1;
	if (!dial())
		return 0;
	it.block = block;
	pthread_attr_init(&a);
	pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
	pthread_attr_setstacksize(&a, 256 << 10);
	/* It may always wake somebody: nobody waits in vain now. */
	__sync_add_and_fetch(&running, 1);
	if (pthread_create(&t, &a, reader, &it) != 0)
		die("no thread to listen to the display server");
	pthread_attr_destroy(&a);
	return 1;
}
