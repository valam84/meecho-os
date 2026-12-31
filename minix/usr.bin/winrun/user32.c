/*
 * user32: classes and windows.
 *
 * A window on the desktop is a surface of the display server, which draws its
 * frame and title and moves it; so here every such window is all client area
 * and begins at (0, 0) of the screen or where the program put it.  Inside it
 * the windows are ours: a tree, each drawing into its part of the bitmap.
 */
#include "gui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NOSIZE		1
#define NOMOVE		2
#define NOZORDER	4
#define NOREDRAW	8
#define NOACTIVATE	0x10
#define SHOWWINDOW	0x40
#define HIDEWINDOW	0x80
#define USE_DEFAULT	((int)0x80000000)
#define BAD_WINDOW	1400

static struct window *locked_window;
static struct window the_desktop = { .style = WS_VISIBLE };
struct window *desktop = &the_desktop;
u32 layout = 1;
static struct class *classes;

static HANDLE
handle(const struct window *w)
{
	return w != NULL ? w->t.h : NULL;
}

static HANDLE
desktop_handle(void)
{
	LOCKED;

	if (the_desktop.t.h == NULL) {
		static wc name[] = u"#32769";
		static struct class c = { .name = name, .atom = 32769,
		    .proc = default_proc, .wide = 1 };

		connect_display();
		name_thing(&the_desktop, G_WINDOW);
		the_desktop.class = &c;
		the_desktop.proc = default_proc;
		the_desktop.wide = 1;
		the_desktop.r = (RECT){ 0, 0, screen_w, screen_h };
	}
	return the_desktop.t.h;
}

struct window *
window_of(HANDLE h)
{
	LOCKED;

	return h == NULL ? NULL : thing_of(h, G_WINDOW);
}

struct window *
root_of(struct window *w)
{
	while (w->parent != NULL && w->parent != desktop)
		w = w->parent;
	return w;
}

int
shown(const struct window *w)
{
	for (; w != NULL && w != desktop; w = w->parent)
		if (!(w->style & WS_VISIBLE) || w->dying)
			return 0;
	return w != NULL;
}

POINT
origin(const struct window *w)
{
	POINT p = { 0, 0 };

	for (; w->parent != NULL && w->parent != desktop; w = w->parent) {
		p.x += w->r.left + w->edge;
		p.y += w->r.top + w->edge;
	}
	if (w)
		p.y += w->menu_height;
	return p;
}

RECT
client(const struct window *w)
{
	return (RECT){ 0, 0, MAX(0, w->r.right - w->r.left - 2 * w->edge -
	    ((w->style & WS_VSCROLL) ? BAR_SIZE : 0)),
	    MAX(0, w->r.bottom - w->r.top - 2 * w->edge - w->menu_height -
	    ((w->style & WS_HSCROLL) ? BAR_SIZE : 0)) };
}

/* Where its client area begins on the screen. */
static POINT
on_screen(struct window *w)
{
	POINT p = origin(w);
	struct window *r = root_of(w);

	if (w != desktop) {
		p.x += r->r.left;
		p.y += r->r.top;
	}
	return p;
}

/* ---- what of a window is to be seen ---- */

void
visible_part(struct dc *d)
{
	struct window *w = d->win, *up, *s;
	struct region *v = &d->vis;
	RECT r;
	POINT o;

	v->n = 0;
	d->bm = NULL;
	if (w == desktop || w->dying)
		return;
	open_surface(root_of(w));
	d->bm = shown_bitmap(root_of(w));
	o = origin(w);
	r = client(w);
	if (d->whole)
		r = (RECT){ 0, 0, w->r.right - w->r.left,
		    w->r.bottom - w->r.top };
	d->ox = o.x - (d->whole ? w->edge : 0);
	d->oy = o.y - (d->whole ? w->edge + w->menu_height : 0);
	if (!shown(w) || w->quiet)
		return;
	shift(&r, d->ox, d->oy);
	rgn_rect(v, &r);
	/* A drop-down would be a separate window on Windows. Here it
	 * must also cover siblings that normally paint across each other. */
	for (s = w->child; s != NULL; s = s->next) {
		if (!(s->style & WS_VISIBLE) ||
		    (!(w->style & WS_CLIPCHILDREN) && !d->whole && !s->overlay))
			continue;
		r = s->r;
		shift(&r, o.x, o.y);
		rgn_cut(v, &r);
	}
	for (; (up = w->parent) != desktop; w = up) {
		struct region c = NO_REGION;

		if (up->quiet) {
			v->n = 0;
			return;
		}
		o = origin(up);
		r = client(up);
		shift(&r, o.x, o.y);
		rgn_rect(&c, &r);
		rgn_and(v, &c);
		rgn_free(&c);
		for (s = up->child; s != w; s = s->next)
			if ((s->style & WS_VISIBLE) &&
			    ((w->style & WS_CLIPSIBLINGS) || s->overlay)) {
				r = s->r;
				shift(&r, o.x, o.y);
				rgn_cut(v, &r);
			}
	}
	if (d->painting) {
		struct region u = NO_REGION;

		rgn_copy(&u, &d->upd);
		rgn_move(&u, d->ox, d->oy);
		rgn_and(v, &u);
		rgn_free(&u);
	}
}

/* r in the client area, or NULL for all of it. */
void
invalidate(struct window *w, const RECT *r, int erase, int children)
{
	RECT all = client(w), part;
	struct window *c;
	LOCKED;

	if (w == desktop) {
		for (c = w->child; c != NULL; c = c->next)
			invalidate(c, NULL, 1, 1);
		return;
	}
	if (!shown(w) || !cross(&part, r != NULL ? r : &all, &all))
		return;
	if (w->menu_height || (w->style & (WS_VSCROLL | WS_HSCROLL)))
		w->nc = 1;
	rgn_add(&w->upd, &part);
	if (w->upd.n > 40) {		/* more trouble than it is worth */
		part = rgn_box(&w->upd);
		rgn_rect(&w->upd, &part);
	}
	w->erase |= erase;
	if (children)
		for (c = w->child; c != NULL; c = c->next) {
			RECT q = part;

			if (!(c->style & WS_VISIBLE) ||
			    !cross(&q, &q, &c->r))
				continue;
			c->nc |= c->edge != 0;
			shift(&q, -c->r.left - c->edge, -c->r.top - c->edge);
			invalidate(c, &q, 1, 1);
		}
	poke(w->q);
}

static void
validate(struct window *w, const RECT *r)
{
	LOCKED;

	if (r == NULL)
		w->upd.n = 0;
	else
		rgn_cut(&w->upd, r);
	if (w->upd.n == 0)
		w->erase = w->nc = 0;
}

/* A window with something to paint, the holder before what it holds. */
struct window *
paintable(struct window *w, struct queue *q)
{
	struct window *c, *f;

	if (w != desktop) {
		if (!(w->style & WS_VISIBLE) || w->dying || w == locked_window)
			return NULL;
		if (w->upd.n > 0 && w->q == q && !w->quiet && shown(w))
			return w;
	}
	for (c = w->child; c != NULL; c = c->next)
		if ((f = paintable(c, q)) != NULL)
			return f;
	return NULL;
}

static struct dc *
dc_for(struct window *w, int whole)
{
	struct dc *d;
	LOCKED;

	if (!whole && w->class != NULL && (w->class->style & 0x20)) {
		if ((d = w->dc) == NULL) {
			d = w->dc = new_dc();
			d->kept = 1;
			d->win = w;
		}
		return d;
	}
	d = new_dc();
	d->win = w;
	d->whole = whole;
	return d;
}

static void
done_with(struct dc *d)
{
	LOCKED;

	if (!d->kept)
		free_dc(d);
	present(0);
}

static void
erase_now(struct window *w, struct dc *d)
{
	if (w->nc) {
		w->nc = 0;
		tell(w, 0x85, 1, 0);
	}
	if (w->erase) {
		/* Registered dialog procedures may handle WM_ERASEBKGND
		 * without a class brush or without calling DefDlgProc. */
		if (w->class->window_extra >= 30 && w->control) {
			RECT area = client(w);
			fill_brush(d, &area, sys_brush(15));
		}
		w->erase = !tell(w, 0x14, (u64)d->t.h, 0);
	}
}

W HANDLE
BeginPaint(HANDLE h, u8 *ps)
{
	struct window *w = window_of(h);
	struct dc *d;
	RECT box;

	if (w == NULL)
		return fail(BAD_WINDOW), NULL;
	hide_caret(w);
	lock();
	d = dc_for(w, 0);
	box = rgn_box(&w->upd);
	rgn_copy(&d->upd, &w->upd);
	w->upd.n = 0;
	d->painting = 1;
	d->layout = 0;
	unlock(NULL);
	memset(ps, 0, 72);
	FIELD(HANDLE, ps, 0) = d->t.h;
	erase_now(w, d);
	FIELD(BOOL, ps, 8) = w->erase;
	w->erase = 0;
	lock();
	to_logical(d, (POINT *)&box, 2);
	unlock(NULL);
	FIELD(RECT, ps, 12) = box;
	return d->t.h;
}

W BOOL
EndPaint(HANDLE h, const u8 *ps)
{
	struct window *w = window_of(h);
	struct dc *d;

	lock();
	d = thing_of(FIELD(HANDLE, ps, 0), G_DC);
	if (d != NULL) {
		d->painting = 0;
		d->layout = 0;
		d->upd.n = 0;
		done_with(d);
	}
	unlock(NULL);
	if (w != NULL)
		draw_caret(w);
	return 1;
}

/* WM_PAINT here and now, for w and what is in it. */
static void
paint_now(struct window *w)
{
	HANDLE all[256];
	struct window *c;
	int i, n = 0;

	if (w->upd.n > 0 && shown(w) && !w->quiet)
		tell(w, 0x0f, 0, 0);
	lock();
	for (c = w->child; c != NULL && n < 256; c = c->next)
		all[n++] = c->t.h;
	unlock(NULL);
	for (i = 0; i < n; i++)
		if ((c = window_of(all[i])) != NULL)
			paint_now(c);
}

/* Codes are those of proto::Cursor. Win32 has several obsolete aliases. */
static const struct { u16 id; u8 shape; } stock_shapes[] = {
	{ 32512, 0 }, { 32513, 5 }, { 32514, 7 }, { 32515, 6 },
	{ 32516, 11 }, { 32640, 9 }, { 32641, 0 }, { 32642, 3 },
	{ 32643, 4 }, { 32644, 1 }, { 32645, 2 }, { 32646, 9 },
	{ 32648, 10 }, { 32649, 8 }, { 32650, 13 }, { 32651, 12 },
	{ 32671, 0 }, { 32672, 0 }
};
struct cursor { struct thing t; u32 shape; };
static __thread HANDLE current_cursor, pointer_root;
static __thread int chosen;
static __thread POINT cursor_at;

W HANDLE
LoadCursorW(HANDLE m, const wc *n)
{
	static struct cursor cursors[NELEM(stock_shapes)];
	size_t j;
	LOCKED;

	if (m)
		return load_cursor(m, n, 32, 32, 0x8000);
	for (j = 0; j < NELEM(stock_shapes); j++)
		if ((u64)n == stock_shapes[j].id) {
			struct cursor *c = &cursors[j];
			if (!c->t.h) {
				name_thing(c, G_CURSOR);
				c->shape = stock_shapes[j].shape;
				c->t.stock = 1;
			}
			return c->t.h;
		}
	return fail(1814), NULL;
}

static W HANDLE
LoadCursorA(HANDLE m, const char *name)
{
	wc *n = resource_wide(name);
	HANDLE r = LoadCursorW(m, n);

	resource_drop(n);
	return r;
}

static W HANDLE
GetCursor(void)
{
	return chosen ? current_cursor : LoadCursorW(NULL, (wc *)32512);
}

static W HANDLE
SetCursor(HANDLE h)
{
	struct cursor *c;
	struct window *w;
	HANDLE old = GetCursor();
	RECT r;
	LOCKED;

	c = thing_of(h, G_CURSOR);
	if (h && !c && !cursor_rect(h, cursor_at, &r))
		return fail(ERROR_INVALID_HANDLE), NULL;
	current_cursor = h;
	chosen = 1;
	if ((w = window_of(pointer_root)))
		cursor_surface(w, c ? c->shape : 14, c ? NULL : h, cursor_at);
	return old;
}

void
cursor_enter(struct window *root, POINT at)
{
	struct window *prev;
	LOCKED;

	if ((prev = window_of(pointer_root)) && prev != root)
		cursor_surface(prev, 0, NULL, at);
	pointer_root = root ? root->t.h : NULL;
	cursor_at = at;
	SetCursor(GetCursor());
}

static W BOOL
DestroyCursor(HANDLE h)
{
	RECT r;
	LOCKED;

	if (thing_of(h, G_CURSOR))
		return 1;
	if (!cursor_rect(h, cursor_at, &r))
		return fail(ERROR_INVALID_HANDLE);
	if (h == current_cursor)
		SetCursor(NULL);
	return DestroyIcon(h);
}

/* ---- the default procedure ---- */

static void
new_text(struct window *w, const wc *s)
{
	LOCKED;

	free(w->text);
	w->text = NULL;
	if (s != NULL) {
		size_t n = (len16(s) + 1) * 2;

		if ((w->text = malloc(n)) == NULL)
			die("out of memory");
		memcpy(w->text, s, n);
	}
	title_surface(w);
}

static void
draw_edge(struct window *w)
{
	struct dc *d;
	RECT r = { 0, 0, w->r.right - w->r.left, w->r.bottom - w->r.top };
	LOCKED;

	d = dc_for(w, 1);
	if (w->edge)
		frame(d, &r, w->style & WS_DISABLED ? 0xcccccc :
		    focused() == w ? 0x0078d7 : 0x7a7a7a);
	draw_bars(w, d);
	if (w->menu_height)
		draw_menu(w, d);
	free_dc(d);
}

/* What the program allows; the server is told the same. */
static void
limits_of(struct window *w, int out[4])
{
	int m[10] = { 0, 0, screen_w, screen_h, 0, 0, 1, 1, 32767, 32767 };

	if ((w->style & WS_THICKFRAME) || !(w->style & (WS_POPUP | WS_CHILD)))
		tell(w, 0x24, 0, (i64)m);
	if (!(w->style & WS_THICKFRAME)) {
		m[6] = m[8] = MAX(1, w->r.right - w->r.left);
		m[7] = m[9] = MAX(1, w->r.bottom - w->r.top);
	}
	memcpy(out, m + 6, 16);
	lock();
	limit_surface(w, MAX(1, m[6]), MAX(1, m[7]), m[8] >= 32767 ? 0 : m[8],
	    m[9] >= 32767 ? 0 : m[9]);
	unlock(NULL);
}

static void
end_window(struct window *w)
{
	if (w->q == my_queue())
		destroy(w);
}

W i64
default_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	struct dc *d;
	u8 ps[72];
	int n;

	if (w == NULL)
		return 0;
	switch (msg) {
	case 0x215:					/* WM_CAPTURECHANGED */
		if (w->tracking) {
			w->tracking = 0;
			invalidate(w, NULL, 0, 0);
		}
		return 0;
	case 0x81:					/* WM_NCCREATE */
		new_text(w, (u64)FIELD(wc *, lp, 56) < 0x10000 ? NULL :
		    FIELD(wc *, lp, 56));
		return 1;
	case 0x0c:					/* WM_SETTEXT */
		new_text(w, (wc *)lp);
		return 1;
	case 0x0d: {					/* WM_GETTEXT */
		LOCKED;

		if (wp == 0)
			return 0;
		n = w->text != NULL ? MIN(len16(w->text), wp - 1) : 0;
		memcpy((wc *)lp, w->text, n * 2);
		((wc *)lp)[n] = 0;
		return n;
	}
	case 0x0e: {					/* WM_GETTEXTLENGTH */
		LOCKED;

		return w->text != NULL ? len16(w->text) : 0;
	}
	case 0x0b:					/* WM_SETREDRAW */
		w->quiet = !wp;
		layout++;
		return 0;
	case 0x0f:					/* WM_PAINT */
		BeginPaint(h, ps);
		EndPaint(h, ps);
		return 0;
	case 0x14: {					/* WM_ERASEBKGND */
		RECT r;
		struct brush *b;
		LOCKED;

		d = thing_of((HANDLE)wp, G_DC);
		if (d == NULL || w->class->background == NULL ||
		    (b = brush_of(w->class->background)) == NULL)
			return 0;
		r = client(w);
		fill_brush(d, &r, b);
		return 1;
	}
	case 0x85:					/* WM_NCPAINT */
		draw_edge(w);
		return 0;
	case 0x86: return 1;				/* WM_NCACTIVATE */
	case 0x10:					/* WM_CLOSE */
		end_window(w);
		return 0;
	case 0x11: return 1;				/* WM_QUERYENDSESSION */
	case 0x112:					/* WM_SYSCOMMAND */
		if ((wp & 0xfff0) == 0xf060)
			tell(w, 0x10, 0, 0);
		return 0;
	case 0x104:					/* WM_SYSKEYDOWN */
		if (wp == 0x73 && (lp >> 29 & 1))
			post(root_of(w), 0x112, 0xf060, 0);
		return 0;
	case 0x06:					/* WM_ACTIVATE */
		if ((wp & 0xffff) != 0)
			set_focus(w);
		return 0;
	case 0x21:					/* WM_MOUSEACTIVATE */
		if ((w->style & WS_CHILD) && w->parent != desktop &&
		    (n = tell(w->parent, msg, wp, lp)) != 0)
			return n;
		return 1;
	case 0x20:					/* WM_SETCURSOR */
		if ((w->style & WS_CHILD) && w->parent != desktop &&
		    tell(w->parent, msg, wp, lp))
			return 1;
		if ((HANDLE)wp == h) {
			if ((u16)lp != 1)
				SetCursor(LoadCursorW(NULL, (wc *)32512));
			else if (w->class->cursor)
				SetCursor(w->class->cursor);
			else if (!cmpi16(w->class->name, u"Edit"))
				SetCursor(LoadCursorW(NULL, (wc *)32513));
			else if (w->class->ours)
				SetCursor(LoadCursorW(NULL, (wc *)32512));
		}
		return 0;
	case 0x84: {					/* WM_NCHITTEST */
		POINT o = on_screen(w), p = { (short)lp, (short)(lp >> 16) };
		RECT r = client(w);

		p.x -= o.x;
		p.y -= o.y;
		if (p.y < 0 && w->menu_height)
			return 5;
		if (p.x >= r.right && (w->style & WS_VSCROLL))
			return 7;
		if (p.y >= r.bottom && (w->style & WS_HSCROLL))
			return 6;
		return p.x >= 0 && p.y >= 0 && p.x < r.right &&
		    p.y < r.bottom ? 1 : 18;
	}
	case 0x46: {					/* ..POSCHANGING */
		int l[4], *p = (int *)lp;

		if ((w->style & WS_THICKFRAME) && !(w->style & WS_CHILD) &&
		    !(p[8] & NOSIZE)) {
			limits_of(w, l);
			p[6] = MAX(l[0], MIN(l[2], p[6]));
			p[7] = MAX(l[1], MIN(l[3], p[7]));
		}
		return 0;
	}
	case 0x47: {					/* ..POSCHANGED */
		u32 how = FIELD(u32, lp, 32);
		RECT r = client(w);
		POINT at = { w->r.left + w->edge, w->r.top + w->edge };

		if (!(how & 0x1000))
			tell(w, 0x03, 0, (u32)(u16)at.x | (u32)(u16)at.y << 16);
		if (!(how & 0x800))
			tell(w, 0x05, 0, (u32)(u16)r.right |
			    (u32)(u16)r.bottom << 16);
		return 0;
	}
	case 0x20a: case 0x20e:				/* the wheels */
		if ((w->style & WS_CHILD) && w->parent != desktop)
			return tell(w->parent, msg, wp, lp);
		return 0;
	case 0x205: {					/* WM_RBUTTONUP */
		POINT o = on_screen(w);

		return tell(w, 0x7b, (u64)h, (u32)(u16)((short)lp + o.x) |
		    (u32)(u16)((short)(lp >> 16) + o.y) << 16);
	}
	case 0x7b:					/* WM_CONTEXTMENU */
		if ((w->style & WS_CHILD) && w->parent != desktop)
			tell(w->parent, msg, wp, lp);
		return 0;
	case 0x55: return w->wide ? 2 : 1;				/* WM_NOTIFYFORMAT */
	case 0x132: case 0x133: case 0x134: case 0x135: case 0x136:
	case 0x137: case 0x138: {			/* WM_CTLCOLOR... */
		LOCKED;
		n = msg == 0x133 || msg == 0x134 ? 5 : 15;
		if ((d = thing_of((HANDLE)wp, G_DC)) != NULL) {
			d->s.text = SWAP(sys_color(8));
			d->s.back = SWAP(sys_color(n));
		}
		return (i64)sys_brush(n)->t.h;
	}
	}
	return 0;
}

static W i64
DefWindowProcA(HANDLE h, u32 msg, u64 w, i64 l)
{
	return call_proc(default_proc, 1, h, msg, w, l, 0);
}

/* ---- where a window is ---- */

static void
link_window(struct window *w, struct window *parent, HANDLE after)
{
	struct window **p = &parent->child, *a;

	if (after == (HANDLE)1)
		while (*p != NULL)
			p = &(*p)->next;
	else if ((i64)after > 0 && (a = window_of(after)) != NULL &&
	    a->parent == parent)
		p = &a->next;
	w->next = *p;
	w->parent = parent;
	*p = w;
	layout++;
}

static void
unlink_window(struct window *w)
{
	struct window **p;

	if (w->parent == NULL)
		return;
	for (p = &w->parent->child; *p != NULL && *p != w; p = &(*p)->next)
		;
	if (*p == w)
		*p = w->next;
	layout++;
}

void
set_pos(struct window *w, HANDLE after, int x, int y, int cx, int cy, u32 how)
{
	struct {
		HANDLE h, after;
		int x, y, cx, cy;
		u32 how;
	} p = { w->t.h, after, x, y, cx, cy, how };
	RECT was = w->r;
	int root = w->parent == desktop, seen = shown(w), sized;
	HANDLE h = w->t.h;

	if (how & NOMOVE)
		p.x = was.left, p.y = was.top;
	if (how & NOSIZE)
		p.cx = was.right - was.left, p.cy = was.bottom - was.top;
	p.cx = MAX(0, MIN(p.cx, 32767));
	p.cy = MAX(0, MIN(p.cy, 32767));
	if (!(how & 0x400))
		tell(w, 0x46, 0, (i64)&p);
	if (window_of(h) != w)
		return;
	if (root) {
		p.cx = MAX(1, p.cx);
		p.cy = MAX(1, p.cy);
	}
	how = p.how;
	if (p.cx != was.right - was.left || p.cy != was.bottom - was.top ||
	    (how & 0x20)) {
		struct { RECT r[3]; void *pos; } n = { { { p.x, p.y,
		    p.x + p.cx, p.y + p.cy }, was, client(w) }, &p };

		tell(w, 0x83, 1, (i64)&n);
		if (window_of(h) != w)
			return;
	}
	lock();
	sized = p.cx != was.right - was.left || p.cy != was.bottom - was.top;
	if (!sized)
		how |= NOSIZE | 0x800;
	if (p.x == was.left && p.y == was.top)
		how |= NOMOVE | 0x1000;
	if (!(how & NOZORDER) && w->parent != NULL) {
		struct window *next = w->next;

		unlink_window(w);
		link_window(w, w->parent, p.after);
		if (w->next == next)
			how |= NOZORDER;
	}
	if ((how & HIDEWINDOW) && (w->style & WS_VISIBLE)) {
		if (!root && seen)
			invalidate(w->parent, &w->r, 1, 1);
		w->style &= ~WS_VISIBLE;
		w->upd.n = 0;
		if (root)
			close_surface(w);
		layout++;
	}
	w->r = (RECT){ p.x, p.y, p.x + p.cx, p.y + p.cy };
	layout++;
	if ((how & SHOWWINDOW) && !(w->style & WS_VISIBLE)) {
		w->style |= WS_VISIBLE;
		how &= ~NOREDRAW;
		seen = 0;
		if (root)
			open_surface(w);
	}
	if (root && sized)
		size_surface(w);
	if (shown(w) && !(how & NOREDRAW) &&
	    (!seen || !(how & NOSIZE) || !(how & NOMOVE) ||
	    !(how & NOZORDER))) {
		if (!root) {
			if (seen)
				invalidate(w->parent, &was, 1, 1);
			invalidate(w->parent, &w->r, 1, 1);
			w->nc |= w->edge != 0;
			invalidate(w, NULL, 1, 1);
		} else if (!seen || (sized && (w->class->style & 3)))
			invalidate(w, NULL, 1, 1);
		else if (sized) {
			int ow = was.right - was.left;
			int oh = was.bottom - was.top;

			invalidate(w, &(RECT){ ow, 0, p.cx, p.cy }, 1, 1);
			invalidate(w, &(RECT){ 0, oh, p.cx, p.cy }, 1, 1);
		}
	}
	unlock(NULL);
	if ((how & (NOSIZE | NOMOVE | NOZORDER | SHOWWINDOW | HIDEWINDOW |
	    0x20)) != (NOSIZE | NOMOVE | NOZORDER)) {
		p.how = how;
		tell(w, 0x47, 0, (i64)&p);
	}
	if (window_of(h) == w && root && (how & HIDEWINDOW))
		forget_active(w);
	else if (window_of(h) == w && root && !(how & NOACTIVATE) &&
	    (w->style & WS_VISIBLE))
		activate(w);
}

void
show_window(struct window *w, int how)
{
	int on = how != 0, root = w->parent == desktop;
	HANDLE h = w->t.h;
	RECT r;

	if (root && !w->shown_once && on) {
		int l[4];

		limits_of(w, l);
		if (!connect_display())
			die("this program has a window, and no display server "
			    "is running (start one with \"desktop\")");
	}
	if (!(w->style & WS_VISIBLE) != !on) {
		tell(w, 0x18, on, 0);
		if (window_of(h) != w)
			return;
		if (!root && !shown(w->parent)) {
			lock();
			w->style ^= WS_VISIBLE;
			layout++;
			unlock(NULL);
			return;
		}
		set_pos(w, NULL, 0, 0, 0, 0, NOSIZE | NOMOVE |
		    (on ? SHOWWINDOW : HIDEWINDOW) |
		    (!root || how == 4 || how == 7 || how == 8 || !on ?
		    NOACTIVATE | NOZORDER : 0));
	} else if (on && root && how != 4 && how != 7 && how != 8)
		activate(w);
	if (window_of(h) != w || !on || w->shown_once)
		return;
	w->shown_once = 1;
	if (root && !(w->style & WS_POPUP)) {
		r = client(w);
		tell(w, 0x05, 0, (u32)(u16)r.right | (u32)(u16)r.bottom << 16);
		if (window_of(h) == w)
			tell(w, 0x03, 0, (u32)(u16)w->r.left |
			    (u32)(u16)w->r.top << 16);
	}
}

/* ---- the end of a window ---- */

static void
tell_all(struct window *w, u32 msg)
{
	HANDLE all[1024];
	struct window *c;
	int i, n = 0;

	if (msg == 0x02)
		tell(w, msg, 0, 0);
	lock();
	for (c = w->child; c != NULL && n < 1024; c = c->next)
		all[n++] = c->t.h;
	unlock(NULL);
	for (i = 0; i < n; i++)
		if ((c = window_of(all[i])) != NULL)
			tell_all(c, msg);
}


static void
end_tree(struct window *w)
{
	struct prop *p;
	struct dc *d;
	u32 i = 0;

	while (w->child != NULL)
		end_tree(w->child);
	tell(w, 0x82, 0, 0);
	RevokeDragDrop(w->t.h);
	LOCKED;
	if (w->menu_height)
		DestroyMenu((HANDLE)w->id);
	if (w->system_menu)
		DestroyMenu(w->system_menu);
	if (w == locked_window)
		locked_window = NULL;
	window_gone(w);
	w->dying = 1;
	close_surface(w);
	unlink_window(w);
	forget_thing(w);
	while ((d = next_thing(G_DC, &i)) != NULL)
		if (d->win == w) {
			if (d->kept) {
				free_dc(d);
				continue;
			}
			d->win = NULL;
			d->bm = NULL;
			d->stale = 0;
			d->eff.n = 0;
		}
	while ((p = w->props) != NULL) {
		w->props = p->next;
		free(p->name);
		free(p);
	}
	rgn_free(&w->upd);
	free(w->text);
	free(w->extra);
	drop_subclasses(w);
	free(w);
}

void
destroy(struct window *w)
{
	struct window *o;
	HANDLE h = w->t.h;

	if (w->dying & 2)
		return;
	w->dying |= 2;
	do {
		lock();
		for (o = desktop->child; o != NULL; o = o->next)
			if (o->owner == w && o != w && o->q == w->q &&
			    !(o->dying & 2))
				break;
		unlock(NULL);
		if (o != NULL)
			destroy(o);
	} while (o != NULL);
	if ((w->style & WS_CHILD) && w->parent != desktop &&
	    !(w->exstyle & 4))
		tell(w->parent, 0x210, 2 | (w->id & 0xffff) << 16, (i64)h);
	w->dying = 0;		/* it is still a window for the program */
	if ((w->style & WS_VISIBLE) && w->parent != desktop)
		show_window(w, 0);
	else if (w->style & WS_VISIBLE)
		set_pos(w, NULL, 0, 0, 0, 0, NOSIZE | NOMOVE | NOZORDER |
		    NOACTIVATE | HIDEWINDOW);
	if (window_of(h) != w)
		return;
	w->dying = 2;
	forget_active(w);
	/* A hidden dialog may still have given focus to its first tab
	 * stop. WM_KILLFOCUS must arrive while the parent can be notified. */
	if (focused() && (focused() == w || root_of(focused()) == w))
		set_focus(NULL);
	tell_all(w, 0x02);
	if (window_of(h) == w)
		end_tree(w);
}

/* ---- classes ---- */

static struct class *
class_named(const wc *name)
{
	struct class *c;

	make_controls();
	for (c = classes; c != NULL; c = c->next)
		if ((u64)name < 0x10000 ? c->atom == (u64)name :
		    cmpi16(c->name, name) == 0)
			return c;
	return NULL;
}

static u16
add_class(const wc *name, u32 style, const u8 *from, int is_wide, int ours)
{
	static u16 last = 0xc000;
	struct class *c;
	const char *t;
	size_t n;
	LOCKED;

	if (!ours && class_named(name) != NULL && !class_named(name)->ours)
		return fail(1410);
	if ((c = calloc(1, sizeof(*c))) == NULL)
		die("out of memory");
	if ((u64)name < 0x10000) {
		c->atom = (u64)name;
		c->name = dup16("");
	} else {
		n = (len16(name) + 1) * 2;
		if ((c->name = malloc(n)) == NULL)
			die("out of memory");
		memcpy(c->name, name, n);
		c->atom = last++;
	}
	c->style = style;
	c->proc = FIELD(wndproc, from, 8);
	c->extra = FIELD(int, from, 16);
	c->window_extra = FIELD(int, from, 20);
	c->module = FIELD(HANDLE, from, 24);
	c->icon = FIELD(HANDLE, from, 32);
	c->cursor = FIELD(HANDLE, from, 40);
	c->background = FIELD(HANDLE, from, 48);
	t = FIELD(char *, from, 56);
	c->menu = (u64)t < 0x10000 ? (wc *)__UNCONST(t) : is_wide ?
	    dup16(dup8((const wc *)t)) :
	    dup16(t);
	c->wide = is_wide;
	c->ours = ours;
	c->next = classes;
	classes = c;
	return c->atom;
}

/* For control.c: a class of ours. */
void
our_class(const wc *name, u32 style, wndproc f, HANDLE background, int extra)
{
	u8 c[80] = { 0 };

	FIELD(wndproc, c, 8) = f;
	FIELD(int, c, 20) = extra;
	FIELD(HANDLE, c, 48) = background;
	add_class(name, style, c, 1, 1);
}

static W u16 RegisterClassW(const u8 *c)
{ return add_class(FIELD(wc *, c, 64), FIELD(u32, c, 0), c, 1, 0); }
static W u16 RegisterClassExW(const u8 *c)
{ return add_class(FIELD(wc *, c, 64), FIELD(u32, c, 4), c, 1, 0); }

/* A name in bytes, or an atom, as one in UTF-16. */
static wc *
wide_name(const char *s)
{
	return (u64)s < 0x10000 ? (wc *)__UNCONST(s) : dup16(s);
}
static void
drop_name(wc *s)
{
	if ((u64)s >= 0x10000)
		free(s);
}

static u16
class_of_bytes(const u8 *c, u32 style)
{
	wc *n = wide_name(FIELD(char *, c, 64));
	u16 a = add_class(n, style, c, 0, 0);

	drop_name(n);
	return a;
}
static W u16 RegisterClassA(const u8 *c)
{ return class_of_bytes(c, FIELD(u32, c, 0)); }
static W u16 RegisterClassExA(const u8 *c)
{ return class_of_bytes(c, FIELD(u32, c, 4)); }

static W BOOL
UnregisterClassW(const wc *name, HANDLE module)
{
	struct class **p, *c;
	LOCKED;

	for (p = &classes; (c = *p) != NULL; p = &c->next)
		if (!c->ours && ((u64)name < 0x10000 ? c->atom == (u64)name :
		    cmpi16(c->name, name) == 0)) {
			*p = c->next;	/* a window may still hold it */
			return 1;
		}
	return fail(1411);
}
static W BOOL
UnregisterClassA(const char *name, HANDLE module)
{
	wc *n = wide_name(name);
	BOOL r = UnregisterClassW(n, module);

	drop_name(n);
	return r;
}

static BOOL
class_info(const wc *name, u8 *out, int ex)
{
	struct class *c;
	LOCKED;

	if ((c = class_named(name)) == NULL)
		return fail(1411);
	FIELD(u32, out, ex ? 4 : 0) = c->style;
	FIELD(wndproc, out, 8) = c->proc;
	FIELD(int, out, 16) = c->extra;
	FIELD(int, out, 20) = c->window_extra;
	FIELD(HANDLE, out, 24) = c->module;
	FIELD(HANDLE, out, 32) = c->icon;
	FIELD(HANDLE, out, 40) = c->cursor;
	FIELD(HANDLE, out, 48) = c->background;
	FIELD(void *, out, 56) = c->menu;
	FIELD(const void *, out, 64) = name;
	if (ex)
		FIELD(HANDLE, out, 72) = c->small_icon;
	return c->atom;
}
static W BOOL GetClassInfoW(HANDLE m, const wc *n, u8 *c)
{ return class_info(n, c, 0); }
static W BOOL GetClassInfoExW(HANDLE m, const wc *n, u8 *c)
{ return class_info(n, c, 1); }

static W int
GetClassNameW(HANDLE h, wc *out, int n)
{
	struct window *w = window_of(h);
	int k;

	if (w == NULL || n <= 0)
		return fail(BAD_WINDOW);
	k = MIN((int)len16(w->class->name), n - 1);
	memcpy(out, w->class->name, k * 2);
	out[k] = 0;
	return k;
}
static W int
GetClassNameA(HANDLE h, char *out, int n)
{
	wc t[256];

	if (!GetClassNameW(h, t, 256))
		return 0;
	n = MIN((int)to8(t, len16(t), out, n - 1), n - 1);
	out[n] = 0;
	return n;
}

/* ---- making a window ---- */

HANDLE
create(u32 ex, const wc *class, const wc *name, u32 style, int x, int y,
    int cx, int cy, HANDLE parent, HANDLE menu, HANDLE module, void *arg)
{
	struct window *w, *p = window_of(parent);
	struct class *c;
	HANDLE h;
	u8 s[80] = { 0 };

	desktop_handle();
	if (parent == (HANDLE)(i64)-3)		/* HWND_MESSAGE: never seen */
		parent = NULL;
	else if (parent != NULL && p == NULL)
		return fail(BAD_WINDOW), NULL;
	if ((c = class_named(class)) == NULL) {
		TRACE("no class %s", (u64)class < 0x10000 ? "(by number)" :
		    dup8(class));
		return fail(1407), NULL;
	}
	if ((style & WS_CHILD) && p == NULL)
		return fail(1406), NULL;	/* ..TLW_WITH_WSCHILD */
	if (p == desktop)
		p = NULL;
	if (!(style & (WS_CHILD | WS_POPUP)))
		style |= WS_CAPTION;
	if (!(style & WS_CHILD))
		style |= WS_CLIPSIBLINGS;
	if (x == USE_DEFAULT) {
		static int step;

		x = y = 26 * (step++ % 8);
	}
	if (y == USE_DEFAULT)
		y = x;
	if (cx == USE_DEFAULT) {
		cx = MIN(900, screen_w * 3 / 4);
		cy = MIN(640, screen_h * 3 / 4);
	}
	if (cy == USE_DEFAULT)
		cy = cx * 2 / 3;
	if ((w = calloc(1, sizeof(*w))) == NULL || (c->window_extra > 0 &&
	    (w->extra = calloc(1, c->window_extra)) == NULL))
		die("out of memory");
	w->class = c;
	w->q = my_queue();
	w->proc = c->proc;
	w->wide = c->wide;
	w->style = style & ~WS_VISIBLE;
	w->exstyle = ex;
	w->module = module;
	if (!(style & WS_CHILD)) {
		if (!menu && c->menu)
			menu = LoadMenuW(c->module, c->menu);
		if (thing_of(menu, G_MENU))
			w->menu_height = MENU_HEIGHT;
	}
	w->bars[0][1] = w->bars[1][1] = 100;
	w->id = (u64)menu;
	if ((style & WS_CHILD) && ((ex & WS_EX_CLIENTEDGE) ||
	    (style & WS_BORDER)))
		w->edge = 1;
	w->r = (RECT){ x, y, x + MAX(0, cx), y + MAX(0, cy) };
	if (!(style & WS_CHILD) && p != NULL)
		w->owner = root_of(p);
	lock();
	h = name_thing(w, G_WINDOW);
	link_window(w, (style & WS_CHILD) ? p : desktop,
	    (style & WS_CHILD) ? (HANDLE)1 : NULL);
	unlock(NULL);

	FIELD(void *, s, 0) = arg;
	FIELD(HANDLE, s, 8) = module;
	FIELD(HANDLE, s, 16) = menu;
	FIELD(HANDLE, s, 24) = parent;
	FIELD(int, s, 32) = cy;
	FIELD(int, s, 36) = cx;
	FIELD(int, s, 40) = y;
	FIELD(int, s, 44) = x;
	FIELD(u32, s, 48) = style;
	FIELD(const wc *, s, 56) = name;
	FIELD(const wc *, s, 64) = class;
	FIELD(u32, s, 72) = ex;
	if (!(style & WS_CHILD)) {
		int l[4];

		limits_of(w, l);
	}
	{
		struct { u8 *create; HANDLE after; } cbt = { s, NULL };

		if (run_hook(5, 3, (u64)h, (i64)&cbt) || window_of(h) != w) {
			if (window_of(h) == w)
				end_tree(w);
			return NULL;
		}
	}
	if (!tell(w, 0x81, 0, (i64)s)) {
		if (window_of(h) == w)
			end_tree(w);
		return NULL;
	}
	{
		RECT r = w->r;

		tell(w, 0x83, 0, (i64)&r);
		if (window_of(h) != w)
			return NULL;
	}
	if (tell(w, 0x01, 0, (i64)s) == -1) {
		if (window_of(h) == w)
			destroy(w);
		return NULL;
	}
	if (window_of(h) != w)
		return NULL;
	if (style & (WS_CHILD | WS_POPUP)) {
		RECT r = client(w);

		tell(w, 0x05, 0, (u32)(u16)r.right | (u32)(u16)r.bottom << 16);
		tell(w, 0x03, 0, (u32)(u16)(w->r.left + w->edge) |
		    (u32)(u16)(w->r.top + w->edge) << 16);
		if ((style & WS_CHILD) && !(ex & 4) && window_of(h) == w)
			tell(w->parent, 0x210, 1 | (w->id & 0xffff) << 16,
			    (i64)h);
	}
	if ((style & WS_VISIBLE) && window_of(h) == w)
		show_window(w, 5);
	return window_of(h) == w ? h : NULL;
}

static W HANDLE
CreateWindowExW(u32 ex, const wc *class, const wc *name, u32 style, int x,
    int y, int cx, int cy, HANDLE parent, HANDLE menu, HANDLE module, void *arg)
{
	return create(ex, class, name, style, x, y, cx, cy, parent, menu,
	    module, arg);
}
static W HANDLE
CreateWindowExA(u32 ex, const char *class, const char *name, u32 style, int x,
    int y, int cx, int cy, HANDLE parent, HANDLE menu, HANDLE module, void *arg)
{
	wc *c = wide_name(class), *n = wide_name(name);
	HANDLE h = create(ex, c, n, style, x, y, cx, cy, parent, menu, module,
	    arg);

	drop_name(c);
	drop_name(n);
	return h;
}

static W BOOL
DestroyWindow(HANDLE h)
{
	struct window *w = window_of(h);

	if (w == NULL || w == desktop)
		return fail(BAD_WINDOW);
	if (w->q != my_queue())
		return fail(ERROR_ACCESS_DENIED);
	destroy(w);
	return 1;
}

/* ---- what programs ask about windows ---- */

#define WINDOW(h) \
	struct window *w = window_of(h); \
	if (w == NULL) \
		return fail(BAD_WINDOW)

static W BOOL
ShowOwnedPopups(HANDLE h, BOOL on)
{
	struct window *child;
	u32 index = 0;
	WINDOW(h);

	while ((child = next_thing(G_WINDOW, &index))) {
		if (child->owner != w || !(child->style & WS_POPUP))
			continue;
		if (on ? child->hidden_by_owner : (child->style & WS_VISIBLE) != 0) {
			child->hidden_by_owner = !on;
			show_window(child, on ? 4 : 0);
			if (window_of(h) != w)
				return 0;
		}
	}
	return 1;
}

static W BOOL IsMenu(HANDLE h) { return thing_of(h, G_MENU) != NULL; }

static W BOOL
ShowWindow(HANDLE h, int how)
{
	BOOL was;
	WINDOW(h);

	was = (w->style & WS_VISIBLE) != 0;
	w->hidden_by_owner = 0;
	show_window(w, how);
	return was;
}
static W BOOL UpdateWindow(HANDLE h) { WINDOW(h); paint_now(w); return 1; }
static W BOOL IsWindow(HANDLE h) { return window_of(h) != NULL; }
static W BOOL IsWindowVisible(HANDLE h) { WINDOW(h); return shown(w); }
static W BOOL IsWindowEnabled(HANDLE h)
{ WINDOW(h); return !(w->style & WS_DISABLED); }
static W BOOL IsIconic(HANDLE h) { return 0; }
static W BOOL IsZoomed(HANDLE h) { return 0; }
static W BOOL IsWindowUnicode(HANDLE h) { WINDOW(h); return w->wide; }

static W BOOL
EnableWindow(HANDLE h, BOOL on)
{
	BOOL was;
	WINDOW(h);

	was = (w->style & WS_DISABLED) != 0;
	if (was != !on) {
		w->style ^= WS_DISABLED;
		if (!on && focused() == w)
			set_focus(NULL);
		tell(w, 0x0a, on != 0, 0);
		if (w->edge != 0)
			draw_edge(w);
	}
	return was;
}

static W BOOL
SetWindowPos(HANDLE h, HANDLE after, int x, int y, int cx, int cy, u32 how)
{
	WINDOW(h);

	if ((i64)after == -1 || (i64)after == -2)
		after = NULL;
	set_pos(w, after, x, y, cx, cy, how);
	return 1;
}
static W BOOL
MoveWindow(HANDLE h, int x, int y, int cx, int cy, BOOL paint)
{
	WINDOW(h);

	set_pos(w, NULL, x, y, cx, cy, NOZORDER | NOACTIVATE |
	    (paint ? 0 : NOREDRAW));
	return 1;
}
static W BOOL BringWindowToTop(HANDLE h)
{ return SetWindowPos(h, NULL, 0, 0, 0, 0, NOMOVE | NOSIZE); }

struct moves { int n, room; struct { HANDLE h, after; int x, y, cx, cy;
    u32 how; } m[]; };
static W HANDLE
BeginDeferWindowPos(int n)
{
	struct moves *m = calloc(1, sizeof(*m) + MAX(1, n) * sizeof(m->m[0]));

	if (m == NULL)
		die("out of memory");
	m->room = MAX(1, n);
	return m;
}
static W HANDLE
DeferWindowPos(HANDLE d, HANDLE h, HANDLE after, int x, int y, int cx, int cy,
    u32 how)
{
	struct moves *m = d;

	if (m->n == m->room) {
		m->room *= 2;
		if ((m = realloc(m, sizeof(*m) + m->room *
		    sizeof(m->m[0]))) == NULL)
			die("out of memory");
	}
	m->m[m->n].h = h;
	m->m[m->n].after = after;
	m->m[m->n].x = x;
	m->m[m->n].y = y;
	m->m[m->n].cx = cx;
	m->m[m->n].cy = cy;
	m->m[m->n++].how = how;
	return m;
}
static W BOOL
EndDeferWindowPos(HANDLE d)
{
	struct moves *m = d;
	int i;

	for (i = 0; i < m->n; i++)
		SetWindowPos(m->m[i].h, m->m[i].after, m->m[i].x, m->m[i].y,
		    m->m[i].cx, m->m[i].cy, m->m[i].how);
	free(m);
	return 1;
}

static W BOOL
GetClientRect(HANDLE h, RECT *r)
{
	WINDOW(h);

	*r = client(w);
	return 1;
}
static W BOOL
GetWindowRect(HANDLE h, RECT *r)
{
	POINT p;
	WINDOW(h);

	*r = w->r;
	if (w->parent != desktop && w->parent != NULL) {
		p = on_screen(w->parent);
		shift(r, p.x, p.y);
	}
	return 1;
}
static W BOOL
ClientToScreen(HANDLE h, POINT *p)
{
	POINT o;
	WINDOW(h);

	o = on_screen(w);
	p->x += o.x;
	p->y += o.y;
	return 1;
}
static W BOOL
ScreenToClient(HANDLE h, POINT *p)
{
	POINT o;
	WINDOW(h);

	o = on_screen(w);
	p->x -= o.x;
	p->y -= o.y;
	return 1;
}
static W int
MapWindowPoints(HANDLE from, HANDLE to, POINT *p, u32 n)
{
	struct window *a = window_of(from), *b = window_of(to);
	POINT x = a != NULL ? on_screen(a) : (POINT){ 0, 0 };
	POINT y = b != NULL ? on_screen(b) : (POINT){ 0, 0 };

	x.x -= y.x;
	x.y -= y.y;
	for (; n > 0; n--, p++) {
		p->x += x.x;
		p->y += x.y;
	}
	return (u16)x.x | (u32)(u16)x.y << 16;
}

static W BOOL
AdjustWindowRectEx(RECT *r, u32 style, BOOL menu, u32 ex)
{
	if (menu)
		r->top -= MENU_HEIGHT;
	if ((style & WS_CHILD) && ((style & WS_BORDER) ||
	    (ex & WS_EX_CLIENTEDGE)))
		*r = (RECT){ r->left - 1, r->top - 1, r->right + 1,
		    r->bottom + 1 };
	return 1;
}
static W BOOL AdjustWindowRect(RECT *r, u32 style, BOOL menu)
{ return AdjustWindowRectEx(r, style, menu, 0); }
static W BOOL AdjustWindowRectExForDpi(RECT *r, u32 s, BOOL m, u32 ex, u32 dpi)
{ return AdjustWindowRectEx(r, s, m, ex); }

static W BOOL
SetWindowTextW(HANDLE h, const wc *s)
{
	WINDOW(h);

	return tell(w, 0x0c, 0, (i64)s) != 0;
}
static W BOOL
SetWindowTextA(HANDLE h, const char *s)
{
	wc *t = s != NULL ? dup16(s) : NULL;
	BOOL r = SetWindowTextW(h, t);

	free(t);
	return r;
}
static W int
GetWindowTextW(HANDLE h, wc *s, int n)
{
	WINDOW(h);

	if (n > 0)
		s[0] = 0;
	return tell(w, 0x0d, n, (i64)s);
}
static W int
GetWindowTextA(HANDLE h, char *s, int n)
{
	wc *t;
	WINDOW(h);

	if (n <= 0)
		return 0;
	if ((t = calloc(n, sizeof(wc))) == NULL)
		die("out of memory");
	tell(w, 0x0d, n, (i64)t);
	n = MIN((int)to8(t, len16(t), s, n - 1), n - 1);
	s[n] = 0;
	free(t);
	return n;
}
static W int GetWindowTextLengthW(HANDLE h)
{ WINDOW(h); return tell(w, 0x0e, 0, 0); }
static W int
GetWindowTextLengthA(HANDLE h)
{
	int n = GetWindowTextLengthW(h);
	wc *t = calloc(n + 1, sizeof(wc));

	if (t == NULL)
		die("out of memory");
	GetWindowTextW(h, t, n + 1);
	n = to8(t, len16(t), NULL, 0);
	free(t);
	return n;
}

static W HANDLE
GetParent(HANDLE h)
{
	struct window *w = window_of(h);

	if (w == NULL)
		return fail(BAD_WINDOW), NULL;
	if (w->style & WS_CHILD)
		return handle(w->parent);
	return w->style & WS_POPUP ? handle(w->owner) : NULL;
}
static W HANDLE
SetParent(HANDLE h, HANDLE to)
{
	struct window *w = window_of(h), *p = window_of(to), *was;

	if (w == NULL || (to != NULL && p == NULL))
		return fail(BAD_WINDOW), NULL;
	desktop_handle();
	lock();
	was = w->parent;
	if (was != desktop && shown(w))
		invalidate(was, &w->r, 1, 1);
	if (was == desktop)
		close_surface(w);
	unlink_window(w);
	link_window(w, p != NULL ? p : desktop, NULL);
	if (p == NULL)
		open_surface(w);
	if (shown(w))
		invalidate(w, NULL, 1, 1);
	unlock(NULL);
	return handle(was);
}
static W HANDLE
GetAncestor(HANDLE h, u32 how)
{
	struct window *w = window_of(h);

	if (w == NULL || w == desktop)
		return NULL;
	if (how == 1)
		return handle(w->parent);
	w = root_of(w);
	while (how == 3 && w->owner != NULL)
		w = w->owner;
	return handle(w);
}
static W HANDLE
GetWindow(HANDLE h, u32 how)
{
	struct window *w = window_of(h), *p;
	LOCKED;

	if (w == NULL)
		return fail(BAD_WINDOW), NULL;
	switch (how) {
	case 0: return handle(w->parent->child);
	case 1:
		while (w->next != NULL)
			w = w->next;
		return handle(w);
	case 2: return handle(w->next);
	case 3:
		for (p = w->parent->child; p != w && p->next != w; p = p->next)
			;
		return p != w ? handle(p) : NULL;
	case 4: return handle(w->owner);
	case 5: return handle(w->child);
	default: return NULL;
	}
}
static W HANDLE GetTopWindow(HANDLE h)
{
	desktop_handle();
	return handle((h != NULL ? window_of(h) : desktop)->child);
}
static W HANDLE GetDesktopWindow(void) { return desktop_handle(); }
static W BOOL
IsChild(HANDLE p, HANDLE h)
{
	struct window *w = window_of(h);

	for (; w != NULL && (w->style & WS_CHILD) && w->parent != NULL;
	    w = w->parent)
		if (w->parent->t.h == p)
			return 1;
	return 0;
}

static W HANDLE
GetDlgItem(HANDLE h, int id)
{
	struct window *w = window_of(h), *c;
	LOCKED;

	for (c = w != NULL ? w->child : NULL; c != NULL; c = c->next)
		if ((int)c->id == id)
			return c->t.h;
	return fail(1421), NULL;
}
static W int GetDlgCtrlID(HANDLE h) { WINDOW(h); return w->id; }
static W BOOL SetDlgItemTextW(HANDLE h, int id, const wc *s)
{ return SetWindowTextW(GetDlgItem(h, id), s); }
static W BOOL SetDlgItemTextA(HANDLE h, int id, const char *s)
{ return SetWindowTextA(GetDlgItem(h, id), s); }
static W u32 GetDlgItemTextW(HANDLE h, int id, wc *s, int n)
{ return GetWindowTextW(GetDlgItem(h, id), s, n); }
static W u32 GetDlgItemTextA(HANDLE h, int id, char *s, int n)
{ return GetWindowTextA(GetDlgItem(h, id), s, n); }
static W i64 SendDlgItemMessageW(HANDLE h, int id, u32 msg, u64 w, i64 l)
{ return send_to(GetDlgItem(h, id), msg, w, l); }
static W i64 SendDlgItemMessageA(HANDLE h, int id, u32 msg, u64 w, i64 l)
{
	struct window *x = window_of(GetDlgItem(h, id));

	return x == NULL ? 0 : call_proc(x->proc, x->wide, x->t.h, msg, w, l,
	    0);
}
static W BOOL
SetDlgItemInt(HANDLE h, int id, u32 v, BOOL is_signed)
{
	char s[16];

	snprintf(s, sizeof(s), is_signed ? "%d" : "%u", v);
	return SetDlgItemTextA(h, id, s);
}
static W u32
GetDlgItemInt(HANDLE h, int id, BOOL *ok, BOOL is_signed)
{
	char s[64], *end;
	i64 v;

	GetDlgItemTextA(h, id, s, sizeof(s));
	v = strtoll(s, &end, 10);
	if (ok != NULL)
		*ok = end != s && *end == 0 && (is_signed ? v == (int)v :
		    v == (u32)v);
	return end != s ? v : 0;
}

static W BOOL
CheckDlgButton(HANDLE h, int id, u32 on)
{
	send_to(GetDlgItem(h, id), 0xf1, on, 0);
	return 1;
}
static W u32 IsDlgButtonChecked(HANDLE h, int id)
{ return send_to(GetDlgItem(h, id), 0xf0, 0, 0); }
static W BOOL
CheckRadioButton(HANDLE h, int from, int to, int id)
{
	for (; from <= to; from++)
		send_to(GetDlgItem(h, from), 0xf1, from == id, 0);
	return 1;
}

typedef W BOOL (*window_proc_)(HANDLE, i64);
static BOOL
each_window(struct window *w, window_proc_ f, i64 arg, int deep, u32 thread)
{
	HANDLE all[1024];
	struct window *c;
	int i, n = 0;

	lock();
	for (c = w->child; c != NULL && n < 1024; c = c->next)
		all[n++] = c->t.h;
	unlock(NULL);
	for (i = 0; i < n; i++) {
		if ((c = window_of(all[i])) == NULL)
			continue;
		if (!f(all[i], arg))
			return 0;
		if (deep && (c = window_of(all[i])) != NULL &&
		    !each_window(c, f, arg, 1, 0))
			return 0;
	}
	return 1;
}
static W BOOL EnumChildWindows(HANDLE h, window_proc_ f, i64 arg)
{
	struct window *w = h != NULL ? window_of(h) : desktop;

	return w != NULL && each_window(w, f, arg, w != desktop, 0);
}
static W BOOL EnumWindows(window_proc_ f, i64 arg)
{ return each_window(desktop, f, arg, 0, 0); }
static W BOOL EnumThreadWindows(u32 id, window_proc_ f, i64 arg)
{ return each_window(desktop, f, arg, 0, id); }

static W HANDLE
FindWindowExW(HANDLE parent, HANDLE after, const wc *class, const wc *name)
{
	struct window *w = parent != NULL ? window_of(parent) : desktop, *c;
	LOCKED;

	if (w == NULL)
		return NULL;
	c = after != NULL && window_of(after) != NULL ? window_of(after)->next :
	    w->child;
	for (; c != NULL; c = c->next)
		if ((class == NULL || ((u64)class < 0x10000 ?
		    c->class->atom == (u64)class :
		    cmpi16(c->class->name, class) == 0)) &&
		    (name == NULL || (c->text != NULL &&
		    cmpi16(c->text, name) == 0)))
			return c->t.h;
	return NULL;
}
static W HANDLE FindWindowW(const wc *class, const wc *name)
{ return FindWindowExW(NULL, NULL, class, name); }
static W HANDLE
FindWindowA(const char *class, const char *name)
{
	wc *c = wide_name(class), *n = wide_name(name);
	HANDLE h = FindWindowW(c, n);

	drop_name(c);
	drop_name(n);
	return h;
}

static struct window *
deepest(struct window *w, POINT p)
{
	struct window *c;

	for (c = w->child; c != NULL; c = c->next)
		if (shown(c) && p.x >= c->r.left && p.y >= c->r.top &&
		    p.x < c->r.right && p.y < c->r.bottom)
			return deepest(c, (POINT){ p.x - c->r.left - c->edge,
			    p.y - c->r.top - c->edge });
	return w;
}
static W HANDLE
WindowFromPoint(POINT p)
{
	struct window *w;
	LOCKED;

	w = deepest(desktop, p);
	return w != desktop ? w->t.h : NULL;
}
static W HANDLE
ChildWindowFromPointEx(HANDLE h, POINT p, u32 flags)
{
	struct window *w = window_of(h), *c;
	RECT r;
	LOCKED;

	if (w == NULL)
		return NULL;
	r = client(w);
	if (p.x < 0 || p.y < 0 || p.x >= r.right || p.y >= r.bottom)
		return NULL;
	for (c = w->child; c != NULL; c = c->next)
		if (p.x >= c->r.left && p.y >= c->r.top && p.x < c->r.right &&
		    p.y < c->r.bottom && (!(flags & 1) || (c->style & WS_VISIBLE)) &&
		    (!(flags & 2) || !(c->style & WS_DISABLED)) &&
		    (!(flags & 4) || !(c->exstyle & 32)))
			return c->t.h;
	return h;
}
static W HANDLE ChildWindowFromPoint(HANDLE h, POINT p)
{ return ChildWindowFromPointEx(h, p, 0); }

static W u32
GetWindowThreadProcessId(HANDLE h, u32 *pid)
{
	WINDOW(h);

	if (pid != NULL)
		*pid = the_first.id;
	return w->q != NULL ? queue_thread(w->q) : the_first.id;
}

/* ---- the longs of a window and of its class ---- */

/*
 * A procedure asked for by a program of the other kind of text is a number
 * that only CallWindowProc() knows: a place here, for the bytes or UTF-16
 * that the procedure takes.
 */
#define PROCS	256
#define PROC_MARK	0xffff0000UL
static struct { wndproc f; int wide; } procs[PROCS];

static i64
proc_number(wndproc f, int is_wide, int asked)
{
	int i;
	LOCKED;

	if (is_wide == asked || control_proc(f) != NULL)
		return (i64)f;
	for (i = 0; i < PROCS && procs[i].f != NULL; i++)
		if (procs[i].f == f && procs[i].wide == is_wide)
			break;
	if (i == PROCS)
		die("more than %d window procedures", PROCS);
	procs[i].f = f;
	procs[i].wide = is_wide;
	return PROC_MARK + i;
}

static wndproc
proc_numbered(i64 v, int *is_wide)
{
	if ((u64)v >= PROC_MARK && (u64)v < PROC_MARK + PROCS) {
		*is_wide = procs[v - PROC_MARK].wide;
		return procs[v - PROC_MARK].f;
	}
	if (control_proc((wndproc)v) != NULL)
		*is_wide = 1;
	return (wndproc)v;
}

static W i64
CallWindowProcW(i64 f, HANDLE h, u32 msg, u64 w, i64 l)
{
	int is_wide = 1;
	wndproc p = proc_numbered(f, &is_wide);

	return call_proc(p, is_wide, h, msg, w, l, 1);
}
static W i64
CallWindowProcA(i64 f, HANDLE h, u32 msg, u64 w, i64 l)
{
	int is_wide = 0;
	wndproc p = proc_numbered(f, &is_wide);

	return call_proc(p, is_wide, h, msg, w, l, 0);
}

static i64
long_of(HANDLE h, int at, int asked, int size)
{
	WINDOW(h);

	if (at >= 0) {
		if (at + size > w->class->window_extra)
			return fail(1413);
		return size == 8 ? FIELD(i64, w->extra, at) :
		    size == 4 ? FIELD(int, w->extra, at) :
		    FIELD(u16, w->extra, at);
	}
	switch (at) {
	case -4: return proc_number(w->proc, w->wide, asked);
	case -6: return (i64)w->module;
	case -8: return (i64)GetParent(h);
	case -12: return w->id;
	case -16: return (int)w->style;
	case -20: return (int)w->exstyle;
	case -21: return w->user;
	default: return fail(1413);
	}
}

static i64
set_long(HANDLE h, int at, i64 v, int asked, int size)
{
	i64 was = long_of(h, at, asked, size);
	u32 both[2];
	WINDOW(h);

	if (at >= 0) {
		if (at + size > w->class->window_extra)
			return 0;
		if (size == 8)
			FIELD(i64, w->extra, at) = v;
		else if (size == 4)
			FIELD(int, w->extra, at) = v;
		else
			FIELD(u16, w->extra, at) = v;
		return was;
	}
	last_error = 0;
	switch (at) {
	case -4:
		w->wide = asked;
		w->proc = proc_numbered(v, &w->wide);
		break;
	case -6: w->module = (HANDLE)v; break;
	case -8:
		if (w->style & WS_CHILD)
			SetParent(h, (HANDLE)v);
		else
			w->owner = window_of((HANDLE)v);
		break;
	case -12: w->id = v; break;
	case -16:
	case -20:
		both[0] = at == -16 ? w->style : w->exstyle;
		both[1] = v;
		tell(w, 0x7c, at, (i64)both);
		if (at == -16) {
			u32 change = (w->style ^ both[1]) & WS_VISIBLE;

			w->style = both[1];
			if (change && w->parent == desktop) {
				lock();
				if (w->style & WS_VISIBLE)
					open_surface(w);
				else
					close_surface(w);
				unlock(NULL);
			}
		} else
			w->exstyle = both[1];
		layout++;
		tell(w, 0x7d, at, (i64)both);
		break;
	case -21: w->user = v; break;
	default: return fail(1413);
	}
	return was;
}

static W i64 GetWindowLongPtrW(HANDLE h, int at) { return long_of(h, at, 1, 8); }
static W i64 GetWindowLongPtrA(HANDLE h, int at) { return long_of(h, at, 0, 8); }
static W int GetWindowLongW(HANDLE h, int at) { return long_of(h, at, 1, 4); }
static W int GetWindowLongA(HANDLE h, int at) { return long_of(h, at, 0, 4); }
static W u16 GetWindowWord(HANDLE h, int at) { return long_of(h, at, 1, 2); }
static W i64 SetWindowLongPtrW(HANDLE h, int at, i64 v)
{ return set_long(h, at, v, 1, 8); }
static W i64 SetWindowLongPtrA(HANDLE h, int at, i64 v)
{ return set_long(h, at, v, 0, 8); }
static W int SetWindowLongW(HANDLE h, int at, int v)
{ return set_long(h, at, at == -16 || at == -20 ? (i64)(u32)v : v, 1, 4); }
static W int SetWindowLongA(HANDLE h, int at, int v)
{ return set_long(h, at, at == -16 || at == -20 ? (i64)(u32)v : v, 0, 4); }

static u64 *
class_long(struct class *c, int at, u64 *tmp)
{
	if (at >= 0 && at + 8 <= (int)sizeof(c->data))
		return (u64 *)((u8 *)c->data + at);
	switch (at) {
	case -8: return (u64 *)&c->menu;
	case -10: return (u64 *)&c->background;
	case -12: return (u64 *)&c->cursor;
	case -14: return (u64 *)&c->icon;
	case -16: return (u64 *)&c->module;
	case -24: return (u64 *)&c->proc;
	case -34: return (u64 *)&c->small_icon;
	case -18: *tmp = c->window_extra; return tmp;
	case -20: *tmp = c->extra; return tmp;
	case -26: *tmp = c->style; return tmp;
	case -32: *tmp = c->atom; return tmp;
	default: return NULL;
	}
}
static W u64
GetClassLongPtrW(HANDLE h, int at)
{
	u64 t, *p;
	WINDOW(h);

	return (p = class_long(w->class, at, &t)) != NULL ? *p : (u64)fail(1413);
}
static W u64
SetClassLongPtrW(HANDLE h, int at, u64 v)
{
	u64 t, *p, was;
	WINDOW(h);

	if ((p = class_long(w->class, at, &t)) == NULL)
		return fail(1413);
	was = *p;
	*p = v;
	if (at == -26)
		w->class->style = v;
	return was;
}

/* ---- properties ---- */

static struct prop **
prop_of(struct window *w, const wc *name)
{
	struct prop **p;

	for (p = &w->props; *p != NULL; p = &(*p)->next)
		if ((u64)name < 0x10000 ? (*p)->name == name :
		    (u64)(*p)->name >= 0x10000 &&
		    cmpi16((*p)->name, name) == 0)
			break;
	return p;
}
static W BOOL
SetPropW(HANDLE h, const wc *name, HANDLE v)
{
	struct prop **p;
	WINDOW(h);
	LOCKED;

	if (*(p = prop_of(w, name)) == NULL) {
		if ((*p = calloc(1, sizeof(**p))) == NULL)
			die("out of memory");
		if ((u64)name < 0x10000)
			(*p)->name = __UNCONST(name);
		else {
			char *s = dup8(name);

			(*p)->name = dup16(s);
			free(s);
		}
	}
	(*p)->v = v;
	return 1;
}
static W HANDLE
GetPropW(HANDLE h, const wc *name)
{
	struct window *w = window_of(h);
	struct prop *p;
	LOCKED;

	return w != NULL && (p = *prop_of(w, name)) != NULL ? p->v : NULL;
}
static W HANDLE
RemovePropW(HANDLE h, const wc *name)
{
	struct window *w = window_of(h);
	struct prop **p, *old;
	HANDLE v;
	LOCKED;

	if (w == NULL || (old = *(p = prop_of(w, name))) == NULL)
		return NULL;
	v = old->v;
	*p = old->next;
	if ((u64)old->name >= 0x10000)
		free(old->name);
	free(old);
	return v;
}
static W BOOL SetPropA(HANDLE h, const char *name, HANDLE v)
{
	wc *n = wide_name(name);
	BOOL r = SetPropW(h, n, v);

	drop_name(n);
	return r;
}
static W HANDLE GetPropA(HANDLE h, const char *name)
{
	wc *n = wide_name(name);
	HANDLE r = GetPropW(h, n);

	drop_name(n);
	return r;
}
static W HANDLE RemovePropA(HANDLE h, const char *name)
{
	wc *n = wide_name(name);
	HANDLE r = RemovePropW(h, n);

	drop_name(n);
	return r;
}

/* ---- painting, as programs ask for it ---- */

static W HANDLE
GetDCEx(HANDLE h, HANDLE rgn, u32 how)
{
	struct window *w;

	desktop_handle();
	w = h != NULL ? window_of(h) : desktop;
	if (w == NULL)
		return fail(BAD_WINDOW), NULL;
	return dc_for(w, how & 1)->t.h;
}
static W HANDLE GetDC(HANDLE h) { return GetDCEx(h, NULL, 0); }
static W HANDLE GetWindowDC(HANDLE h) { return GetDCEx(h, NULL, 1); }
static W int
ReleaseDC(HANDLE h, HANDLE dc)
{
	struct dc *d;
	LOCKED;

	if ((d = thing_of(dc, G_DC)) == NULL)
		return 0;
	done_with(d);
	return 1;
}
static W HANDLE
WindowFromDC(HANDLE dc)
{
	struct dc *d;
	LOCKED;

	d = thing_of(dc, G_DC);
	return d != NULL && d->win != desktop ? handle(d->win) : NULL;
}

static W BOOL
InvalidateRect(HANDLE h, const RECT *r, BOOL erase)
{
	struct window *w = h != NULL ? window_of(h) : desktop;

	if (w == NULL)
		return fail(BAD_WINDOW);
	invalidate(w, r, erase, !(w->style & WS_CLIPCHILDREN));
	return 1;
}
static W BOOL
InvalidateRgn(HANDLE h, HANDLE g, BOOL erase)
{
	struct rgn *r;
	int i;
	WINDOW(h);
	LOCKED;

	if (g == NULL)
		return InvalidateRect(h, NULL, erase);
	if ((r = thing_of(g, G_REGION)) != NULL)
		for (i = 0; i < r->r.n; i++)
			InvalidateRect(h, &r->r.r[i], erase);
	return 1;
}
static W BOOL ValidateRect(HANDLE h, const RECT *r)
{ WINDOW(h); validate(w, r); return 1; }
static W BOOL
ValidateRgn(HANDLE h, HANDLE g)
{
	struct rgn *r;
	int i;
	WINDOW(h);
	LOCKED;

	r = thing_of(g, G_REGION);
	if (r == NULL)
		validate(w, NULL);
	else
		for (i = 0; i < r->r.n; i++)
			validate(w, &r->r.r[i]);
	return 1;
}
static W BOOL
GetUpdateRect(HANDLE h, RECT *r, BOOL erase)
{
	RECT b;
	WINDOW(h);

	b = rgn_box(&w->upd);
	if (r != NULL)
		*r = b;
	if (erase && w->erase) {
		struct dc *d = dc_for(w, 0);

		erase_now(w, d);
		done_with(d);
	}
	return !empty(&b);
}
static W int
GetUpdateRgn(HANDLE h, HANDLE g, BOOL erase)
{
	struct rgn *r;
	WINDOW(h);
	LOCKED;

	if ((r = thing_of(g, G_REGION)) == NULL)
		return 0;
	rgn_copy(&r->r, &w->upd);
	return w->upd.n == 0 ? 1 : w->upd.n == 1 ? 2 : 3;
}
static W BOOL
RedrawWindow(HANDLE h, const RECT *r, HANDLE g, u32 how)
{
	struct window *w = h != NULL ? window_of(h) : desktop;
	struct rgn *x;
	int i, kids;
	LOCKED;

	if (w == NULL)
		return fail(BAD_WINDOW);
	kids = (how & 0x80) || (!(how & 0x40) && !(w->style &
	    WS_CLIPCHILDREN));
	x = g != NULL ? thing_of(g, G_REGION) : NULL;
	if (how & 1) {
		if (x == NULL)
			invalidate(w, r, (how & 4) != 0, kids);
		else
			for (i = 0; i < x->r.n; i++)
				invalidate(w, &x->r.r[i], (how & 4) != 0,
				    kids);
		if (how & 0x400)
			w->nc |= w->edge != 0;
	} else if (how & 8)
		validate(w, x == NULL ? r : NULL);
	unlock(NULL);			/* the program's code runs now */
	if (how & 0x100)
		paint_now(w);
	else if ((how & 0x200) && w->erase && w->upd.n > 0 && w != desktop) {
		struct dc *d = dc_for(w, 0);

		erase_now(w, d);
		done_with(d);
	}
	lock();
	return 1;
}

/* Move what is on the screen and have the rest painted. */
static W int
ScrollWindowEx(HANDLE h, int dx, int dy, const RECT *part, const RECT *within,
    HANDLE rgn, RECT *box, u32 how)
{
	struct dc *d;
	struct region open_ = NO_REGION;
	struct rgn *g;
	struct window *c;
	RECT a, from, to, all;
	int i, y, simple;
	WINDOW(h);

	hide_caret(w);
	lock();
	all = client(w);
	a = all;
	if (part != NULL)
		cross(&a, &a, part);
	if (within != NULL)
		cross(&a, &a, within);
	rgn_rect(&open_, &a);
	d = dc_for(w, 0);
	from = a;
	shift(&from, dx, dy);
	if (touch_dc(d) && cross(&to, &from, &a)) {
		from = to;
		shift(&from, d->ox, d->oy);
		/* All of it has to be there, both here and there. */
		simple = 0;
		for (i = 0; i < d->eff.n; i++) {
			RECT x = a, z;

			shift(&x, d->ox, d->oy);
			if (cross(&z, &x, &d->eff.r[i]) &&
			    memcmp(&z, &x, sizeof(z)) == 0)
				simple = 1;
		}
		if (simple) {
			struct bitmap *b = d->bm;
			int n = (from.right - from.left) * 4;

			for (i = 0; i < from.bottom - from.top; i++) {
				y = dy > 0 ? from.bottom - 1 - i :
				    from.top + i;
				memmove(b->bits + y * b->stride +
				    from.left * 4, b->bits + (y - dy) *
				    b->stride + (from.left - dx) * 4, n);
			}
			damaged(w, &from);
			rgn_cut(&open_, &to);
			/* What was to be painted has moved too. */
			if (w->upd.n > 0) {
				struct region u = NO_REGION;

				rgn_copy(&u, &w->upd);
				rgn_move(&u, dx, dy);
				for (i = 0; i < u.n; i++)
					if (cross(&from, &u.r[i], &a))
						rgn_add(&w->upd, &from);
				rgn_free(&u);
			}
		}
	}
	done_with(d);
	if (box != NULL)
		*box = rgn_box(&open_);
	if (rgn != NULL && (g = thing_of(rgn, G_REGION)) != NULL)
		rgn_copy(&g->r, &open_);
	if (how & 2)
		for (i = 0; i < open_.n; i++)
			invalidate(w, &open_.r[i], (how & 4) != 0, 1);
	i = open_.n;
	rgn_free(&open_);
	if (how & 1)
		for (c = w->child; c != NULL; c = c->next)
			if (part == NULL || cross(&to, part, &c->r)) {
				shift(&c->r, dx, dy);
				layout++;
			}
	unlock(NULL);
	draw_caret(w);
	return i == 0 ? 1 : i == 1 ? 2 : 3;
}
static W BOOL
ScrollWindow(HANDLE h, int dx, int dy, const RECT *part, const RECT *within)
{
	return ScrollWindowEx(h, dx, dy, part, within, NULL, NULL,
	    part == NULL ? 7 : 6) != 0;
}

/* ---- colours, measures, settings ---- */

static const u32 colours[] = {
	0xc8c8c8, 0x000000, 0x99b4d1, 0xbfcddb, 0xf0f0f0, 0xffffff, 0x646464,
	0x000000, 0x000000, 0x000000, 0xb4b4b4, 0xf4f7fc, 0xababab, 0x0078d7,
	0xffffff, 0xf0f0f0, 0xa0a0a0, 0x6d6d6d, 0x000000, 0x000000, 0xffffff,
	0x696969, 0xe3e3e3, 0x000000, 0xffffe1, 0x000000, 0x0066cc, 0xb9d1ea,
	0xd7e4f2, 0x3399ff, 0xf0f0f0,
};

u32
sys_color(int i)
{
	return i >= 0 && i < (int)NELEM(colours) ? SWAP(colours[i]) : 0;
}

struct brush *
sys_brush(int i)
{
	static struct brush b[NELEM(colours)];
	LOCKED;

	if (i < 0 || i >= (int)NELEM(colours))
		i = 5;
	if (b[i].t.h == NULL) {
		b[i].color = colours[i];
		name_thing(&b[i], G_BRUSH);
		b[i].t.stock = 1;
	}
	return &b[i];
}

struct brush *
brush_of(HANDLE h)
{
	if ((u64)h > 0 && (u64)h <= NELEM(colours))
		return sys_brush((u64)h - 1);
	return thing_of(h, G_BRUSH);
}

static W u32 GetSysColor(int i) { return sys_color(i); }
static W HANDLE GetSysColorBrush(int i) { return sys_brush(i)->t.h; }

static W int
GetSystemMetrics(int i)
{
	switch (i) {
	case 0: case 16: case 61: case 78:
		desktop_handle();
		return screen_w;
	case 1: case 17: case 62: case 79:
		desktop_handle();
		return screen_h;
	case 2: case 3: case 9: case 10: case 20: case 21: return 17;
	case 5: case 6: case 45: case 46: case 28: case 29: return 1;
	case 11: case 12: case 13: case 14: return 32;
	case 19: case 75: case 80: return 1;
	case 36: case 37: case 68: case 69: return 4;
	case 43: return 3;
	case 49: case 50: return 16;
	default: return 0;
	}
}
static W int GetSystemMetricsForDpi(int i, u32 dpi)
{ return GetSystemMetrics(i); }

static void
ui_font(u8 *f)
{
	LOGFONTW lf = stock_font(17)->lf;

	memcpy(f, &lf, sizeof(lf));
}

static W BOOL
SystemParametersInfoW(u32 what, u32 n, void *p, u32 how)
{
	int i;

	switch (what) {
	case 0x30:				/* SPI_GETWORKAREA */
		desktop_handle();
		*(RECT *)p = (RECT){ 0, 0, screen_w, screen_h };
		return 1;
	case 0x29: {				/* SPI_GETNONCLIENTMETRICS */
		static const u16 fonts[] = { 24, 124, 224, 316, 408 };
		u8 *m = p;
		u32 size = FIELD(u32, m, 0);

		memset(m, 0, MIN(size, 504));
		FIELD(u32, m, 0) = size;
		FIELD(int, m, 4) = 1;
		FIELD(int, m, 8) = FIELD(int, m, 12) = 17;
		FIELD(int, m, 16) = FIELD(int, m, 20) = 22;
		FIELD(int, m, 116) = FIELD(int, m, 120) = 22;
		FIELD(int, m, 216) = FIELD(int, m, 220) = 19;
		for (i = 0; i < 5; i++)
			ui_font(m + fonts[i]);
		return 1;
	}
	case 0x1f: ui_font(p); return 1;	/* SPI_GETICONTITLELOGFONT */
	case 0x68: *(u32 *)p = 3; return 1;	/* wheel lines */
	case 0x6c: *(u32 *)p = 3; return 1;
	case 0x26: case 0x5e: case 0x42: case 0x1022: case 0x1002: case 0x1012:
	case 0x46: case 0x44: case 0x0e:
		if (p != NULL)
			*(u32 *)p = 0;
		return 1;
	default: return (how | what) != 0;
	}
}
static W BOOL
SystemParametersInfoA(u32 what, u32 n, void *p, u32 how)
{
	if (what == 0x29 || what == 0x1f)
		return fail(ERROR_NOT_SUPPORTED);
	return SystemParametersInfoW(what, n, p, how);
}

static W u32 GetDpiForSystem(void) { return 96; }
static W u32 GetDpiForWindow(HANDLE h) { return 96; }

#define MONITOR	((HANDLE)0x10001)
static W HANDLE MonitorFromWindow(HANDLE h, u32 f) { return MONITOR; }
static W HANDLE MonitorFromPoint(POINT p, u32 f) { return MONITOR; }
static W HANDLE MonitorFromRect(const RECT *r, u32 f) { return MONITOR; }
static W BOOL
GetMonitorInfoW(HANDLE m, u8 *i)
{
	desktop_handle();
	FIELD(RECT, i, 4) = FIELD(RECT, i, 20) =
	    (RECT){ 0, 0, screen_w, screen_h };
	FIELD(u32, i, 36) = 1;
	if (FIELD(u32, i, 0) >= 104)
		memcpy(i + 40, u"\\\\.\\DISPLAY1", 26);
	return 1;
}
typedef W BOOL (*monitor_proc)(HANDLE, HANDLE, RECT *, i64);
static W BOOL
EnumDisplayMonitors(HANDLE dc, const RECT *clip, monitor_proc f, i64 arg)
{
	RECT r;

	desktop_handle();
	r = (RECT){ 0, 0, screen_w, screen_h };
	return f(MONITOR, dc, &r, arg);
}

/* ---- rectangles ---- */

static W BOOL SetRect(RECT *r, int a, int b, int c, int d)
{ *r = (RECT){ a, b, c, d }; return 1; }
static W BOOL SetRectEmpty(RECT *r) { *r = (RECT){ 0, 0, 0, 0 }; return 1; }
static W BOOL CopyRect(RECT *to, const RECT *r) { *to = *r; return 1; }
static W BOOL IsRectEmpty(const RECT *r) { return r == NULL || empty(r); }
static W BOOL EqualRect(const RECT *a, const RECT *b)
{ return memcmp(a, b, sizeof(*a)) == 0; }
static W BOOL OffsetRect(RECT *r, int x, int y) { shift(r, x, y); return 1; }
static W BOOL InflateRect(RECT *r, int x, int y)
{
	*r = (RECT){ r->left - x, r->top - y, r->right + x, r->bottom + y };
	return 1;
}
static W BOOL
IntersectRect(RECT *to, const RECT *a, const RECT *b)
{
	if (cross(to, a, b))
		return 1;
	*to = (RECT){ 0, 0, 0, 0 };
	return 0;
}
static W BOOL
UnionRect(RECT *to, const RECT *a, const RECT *b)
{
	RECT r = { 0, 0, 0, 0 };

	if (!empty(a))
		join(&r, a);
	if (!empty(b))
		join(&r, b);
	*to = r;
	return !empty(to);
}
static W BOOL
SubtractRect(RECT *to, const RECT *a, const RECT *b)
{
	struct region g = NO_REGION;

	rgn_rect(&g, a);
	rgn_cut(&g, b);
	*to = rgn_box(&g);
	rgn_free(&g);
	return !empty(to);
}
static W BOOL PtInRect(const RECT *r, POINT p)
{
	return p.x >= r->left && p.x < r->right && p.y >= r->top &&
	    p.y < r->bottom;
}

/* A DC and a rectangle in it, in the pixels of the DC. */
#define DEVICE(h, r) \
	RECT q = *(r); \
	struct dc *d; \
	LOCKED; \
	if ((d = thing_of((h), G_DC)) == NULL) \
		return fail(ERROR_INVALID_HANDLE); \
	to_device(d, (POINT *)&q, 2)

static W int
FillRect(HANDLE dc, const RECT *r, HANDLE brush)
{
	struct brush *b;
	DEVICE(dc, r);

	if ((b = brush_of(brush)) == NULL)
		return fail(ERROR_INVALID_HANDLE);
	fill_brush(d, &q, b);
	return 1;
}
static W int
FrameRect(HANDLE dc, const RECT *r, HANDLE brush)
{
	struct brush *b;
	DEVICE(dc, r);

	if ((b = brush_of(brush)) == NULL)
		return fail(ERROR_INVALID_HANDLE);
	frame(d, &q, b->color);
	return 1;
}
static W BOOL InvertRect(HANDLE dc, const RECT *r)
{ DEVICE(dc, r); invert(d, &q); return 1; }

static W BOOL
DrawFocusRect(HANDLE dc, const RECT *r)
{
	int i;
	DEVICE(dc, r);

	for (i = q.left; i < q.right; i += 2) {
		invert(d, &(RECT){ i, q.top, i + 1, q.top + 1 });
		invert(d, &(RECT){ i, q.bottom - 1, i + 1, q.bottom });
	}
	for (i = q.top + 1; i < q.bottom - 1; i += 2) {
		invert(d, &(RECT){ q.left, i, q.left + 1, i + 1 });
		invert(d, &(RECT){ q.right - 1, i, q.right, i + 1 });
	}
	return 1;
}

static void
sides(struct dc *d, RECT *r, u32 how, u32 lit, u32 dark)
{
	if (how & 1)
		fill(d, &(RECT){ r->left, r->top, r->left + 1, r->bottom },
		    lit);
	if (how & 2)
		fill(d, &(RECT){ r->left, r->top, r->right, r->top + 1 }, lit);
	if (how & 4)
		fill(d, &(RECT){ r->right - 1, r->top, r->right, r->bottom },
		    dark);
	if (how & 8)
		fill(d, &(RECT){ r->left, r->bottom - 1, r->right,
		    r->bottom }, dark);
	r->left += how & 1;
	r->top += how >> 1 & 1;
	r->right -= how >> 2 & 1;
	r->bottom -= how >> 3 & 1;
}
static W BOOL
DrawEdge(HANDLE dc, RECT *r, u32 edge, u32 how)
{
	DEVICE(dc, r);

	if (edge & 3)
		sides(d, &q, how, edge & 1 ? 0xe3e3e3 : 0xa0a0a0,
		    edge & 1 ? 0x696969 : 0xffffff);
	if (edge & 12)
		sides(d, &q, how, edge & 4 ? 0xffffff : 0x696969,
		    edge & 4 ? 0xa0a0a0 : 0xe3e3e3);
	if (how & 0x800)
		fill(d, &q, colours[15]);
	if (how & 0x2000) {
		to_logical(d, (POINT *)&q, 2);
		*r = q;
	}
	return 1;
}
static W BOOL
DrawFrameControl(HANDLE dc, RECT *r, u32 type, u32 state)
{
	DEVICE(dc, r);

	/* DFC_BUTTON's boxes are control.c's; the rest is a plain face. */
	if (type == 4 && (state & 0x1f) < 0x10) {
		draw_mark(d, &q, (state & 4) != 0, (state & 0x400) != 0,
		    (state & 0x100) != 0);
		return 1;
	}
	fill(d, &q, state & 0x200 ? 0xcce4f7 : 0xe1e1e1);
	frame(d, &q, state & 0x100 ? 0xbfbfbf : 0xadadad);
	return 1;
}

/* ---- the clipboard: this program's own ---- */

static struct { u32 format; void *data; } clip[32];
static int clips, clip_open, clip_number, opened_at;
static HANDLE listeners[128];

static W BOOL
AddClipboardFormatListener(HANDLE h)
{
	size_t i;
	LOCKED;

	if (!window_of(h))
		return fail(BAD_WINDOW);
	for (i = 0; i < NELEM(listeners); i++)
		if (listeners[i] == h)
			return fail(ERROR_ALREADY_EXISTS);
	for (i = 0; i < NELEM(listeners); i++)
		if (!window_of(listeners[i])) {
			listeners[i] = h;
			return 1;
		}
	return fail(ERROR_NOT_ENOUGH_MEMORY);
}

static W BOOL
RemoveClipboardFormatListener(HANDLE h)
{
	size_t i;
	LOCKED;

	for (i = 0; h && i < NELEM(listeners); i++)
		if (listeners[i] == h) {
			listeners[i] = NULL;
			return 1;
		}
	return fail(ERROR_INVALID_PARAMETER);
}
static struct window *clip_owner;

static W BOOL
OpenClipboard(HANDLE h)
{
	LOCKED;

	if (clip_open)
		return fail(ERROR_ACCESS_DENIED);
	opened_at = clip_number;
	clip_open = 1;
	return 1;
}
static W BOOL
CloseClipboard(void)
{
	size_t i;
	LOCKED;

	if (!clip_open)
		return fail(1418);
	clip_open = 0;
	if (clip_number != opened_at)
		for (i = 0; i < NELEM(listeners); i++) {
			struct window *w = window_of(listeners[i]);
			if (w)
				post(w, 0x31d, 0, 0);
		}
	return 1;
}
static W BOOL
EmptyClipboard(void)
{
	LOCKED;

	while (clips > 0)
		if (clip[--clips].format != 2)
			w_free(clip[clips].data);
	clip_number++;
	clip_owner = focused();
	return 1;
}
static void
put_clip(u32 format, void *data)
{
	int i;

	for (i = 0; i < clips; i++)
		if (clip[i].format == format)
			break;
	if (i == (int)NELEM(clip))
		return;
	clip[i].format = format;
	clip[i].data = data;
	if (i == clips)
		clips++;
}
static W HANDLE
SetClipboardData(u32 format, void *data)
{
	LOCKED;

	put_clip(format, data);
	clip_number++;
	return data;
}
static W HANDLE
GetClipboardData(u32 format)
{
	int i;
	void *new = NULL;
	size_t n;
	LOCKED;

	for (i = 0; i < clips; i++)
		if (clip[i].format == format)
			return clip[i].data;
	/* Text of one kind is text of the other. */
	for (i = 0; i < clips; i++) {
		if (format == 13 && (clip[i].format == 1 ||
		    clip[i].format == 7)) {
			char *s = clip[i].data;

			n = to16(s, strlen(s) + 1, NULL, 0);
			if ((new = w_alloc(n * 2, 0)) != NULL)
				to16(s, strlen(s) + 1, new, n);
			break;
		}
		if ((format == 1 || format == 7) && clip[i].format == 13) {
			wc *s = clip[i].data;

			n = to8(s, len16(s) + 1, NULL, 0);
			if ((new = w_alloc(n, 0)) != NULL)
				to8(s, len16(s) + 1, new, n);
			break;
		}
	}
	if (new != NULL)
		put_clip(format, new);
	return new;
}
static W BOOL
IsClipboardFormatAvailable(u32 format)
{
	int i;
	LOCKED;

	for (i = 0; i < clips; i++)
		if (clip[i].format == format || ((format == 1 || format == 7 ||
		    format == 13) && (clip[i].format == 1 ||
		    clip[i].format == 7 || clip[i].format == 13)))
			return 1;
	return 0;
}
static W int CountClipboardFormats(void) { return clips; }
static W u32
EnumClipboardFormats(u32 after)
{
	int i;
	LOCKED;

	if (after == 0)
		return clips > 0 ? clip[0].format : 0;
	for (i = 0; i + 1 < clips; i++)
		if (clip[i].format == after)
			return clip[i + 1].format;
	return 0;
}
static W u32 GetClipboardSequenceNumber(void) { return clip_number; }
static W HANDLE GetClipboardOwner(void) { return NULL; }

/* Names that become numbers: formats and messages. */
static W u32
RegisterClipboardFormatW(const wc *name)
{
	static struct { wc *name; } names[1024];
	u32 i;
	LOCKED;

	for (i = 0; i < NELEM(names) && names[i].name != NULL; i++)
		if (cmpi16(names[i].name, name) == 0)
			return 0xc000 + i;
	if (i == NELEM(names))
		return fail(ERROR_NOT_ENOUGH_MEMORY);
	names[i].name = dup16(dup8(name));
	return 0xc000 + i;
}
static W u32
RegisterClipboardFormatA(const char *name)
{
	wc *n = dup16(name);
	u32 r = RegisterClipboardFormatW(n);

	free(n);
	return r;
}

/* The controls' copy and paste. */
void
put_clipboard(const wc *s, int n)
{
	wc *d = w_alloc((n + 1) * 2, 1);

	if (d == NULL || !OpenClipboard(NULL))
		return;
	memcpy(d, s, n * 2);
	EmptyClipboard();
	SetClipboardData(13, d);
	CloseClipboard();
}
const wc *
get_clipboard(void)
{
	return GetClipboardData(13);
}

/* ---- accelerators ---- */

struct accel { struct thing t; int n; struct { u8 how; u16 key, cmd; } a[]; };

/* The table of a resource has a word more in every row than the program's. */
HANDLE
make_accel(const u8 *from, int n, int step)
{
	struct accel *a = calloc(1, sizeof(*a) + n * sizeof(a->a[0]));
	int i;
	LOCKED;

	if (a == NULL)
		die("out of memory");
	a->n = n;
	for (i = 0; i < n; i++, from += step) {
		a->a[i].how = from[0];
		a->a[i].key = FIELD(u16, from, 2);
		a->a[i].cmd = FIELD(u16, from, 4);
	}
	return name_thing(a, G_ACCEL);
}
static W HANDLE CreateAcceleratorTableW(const u8 *from, int n)
{ return make_accel(from, n, 6); }
static W BOOL
DestroyAcceleratorTable(HANDLE h)
{
	struct accel *a;
	LOCKED;

	if ((a = thing_of(h, G_ACCEL)) == NULL)
		return 0;
	forget_thing(a);
	free(a);
	return 1;
}
static W int
TranslateAcceleratorW(HANDLE h, HANDLE table, const MSG *m)
{
	struct accel *a = thing_of(table, G_ACCEL);
	struct window *w = window_of(h);
	int i, down = m->message == 0x100 || m->message == 0x104;
	int mods = (key_down(0x10) ? 4 : 0) | (key_down(0x11) ? 8 : 0) |
	    (key_down(0x12) ? 16 : 0);

	if (a == NULL || w == NULL || (!down && m->message != 0x102 &&
	    m->message != 0x106))
		return 0;
	for (i = 0; i < a->n; i++) {
		if (a->a[i].key != (m->wParam & 0xffff))
			continue;
		if (a->a[i].how & 1 ? !down || (a->a[i].how & 0x1c) != mods :
		    down)
			continue;
		tell(w, 0x111, a->a[i].cmd | 1 << 16, 0);
		return 1;
	}
	return 0;
}

/* ---- dialogs' way with the keyboard, in any window ---- */

/* The next control with WS_TABSTOP; back: the one before. */
static struct window *
next_tab(struct window *dlg, struct window *from, int back)
{
	struct window *all[1024], *c;
	int i, n = 0, at = -1, k;
	LOCKED;

	for (c = dlg->child; c != NULL && n < 1024; c = c->next) {
		if (c == from)
			at = n;
		all[n++] = c;
	}
	if (at < 0 && back)
		at = 0;
	for (i = 1; i <= n; i++) {
		k = (at + (back ? -i : i) + 2 * n) % n;
		if ((all[k]->style & (WS_TABSTOP | WS_VISIBLE |
		    WS_DISABLED)) == (WS_TABSTOP | WS_VISIBLE))
			return all[k];
	}
	return from;
}
static W HANDLE
GetNextDlgTabItem(HANDLE dlg, HANDLE from, BOOL back)
{
	struct window *w = window_of(dlg);

	return w != NULL ? handle(next_tab(w, window_of(from), back)) : NULL;
}
static W HANDLE
GetNextDlgGroupItem(HANDLE dlg, HANDLE from, BOOL back)
{
	struct window *w = window_of(dlg), *f = window_of(from), *c, *first,
	    *last = NULL, *prev = NULL;
	LOCKED;

	if (w == NULL || w->child == NULL)
		return NULL;
	if (f == NULL)
		return handle(w->child);
	for (first = c = w->child; c != NULL; c = c->next) {
		if (c->style & WS_GROUP) {
			if (last != NULL)
				break;
			first = c;
			prev = NULL;
		}
		if (c == f)
			last = prev != NULL ? prev : c;
		prev = c;
	}
	if (last == NULL)
		return from;
	if (back)
		return handle(f == first ? prev : last);
	return handle(f->next == NULL || f->next == c ? first : f->next);
}

static struct window *
default_button(struct window *dlg)
{
	struct window *c;
	LOCKED;

	for (c = dlg->child; c != NULL; c = c->next)
		if (cmpi16(c->class->name, u"BUTTON") == 0 &&
		    (c->style & 0xf) == 1)
			return c;
	return NULL;
}

int
dialog_key(struct window *dlg, MSG *m)
{
	struct window *f = focused(), *n;
	u32 code;

	if (run_hook(-1, 0, 0, (i64)m))
		return 1;
	if (m->message == 0x100 && f != NULL) {
		code = tell(f, 0x87, m->wParam, (i64)m);
		switch (m->wParam) {
		case 0x09:
			if (code & 2)
				break;
			if ((n = next_tab(dlg, f, key_down(0x10))) != NULL) {
				set_focus(n);
				if (tell(n, 0x87, 0, 0) & 8)
					tell(n, 0xb1, 0, -1);
			}
			return 1;
		case 0x25: case 0x26: case 0x27: case 0x28:
			if (code & 1)
				break;
			n = window_of(GetNextDlgGroupItem(dlg->t.h, f->t.h,
			    m->wParam < 0x27));
			if (n != NULL && n != f) {
				set_focus(n);
				if (tell(n, 0x87, 0, 0) & 0x40)
					tell(n, 0xf5, 0, 0);
			}
			return 1;
		case 0x0d:
			if (code & 4)
				break;
			if (tell(f, 0x87, 0, 0) & 0x30)
				n = f;
			else
				n = default_button(dlg);
			tell(dlg, 0x111, n != NULL ? (u16)n->id : 1,
			    (i64)handle(n));
			return 1;
		case 0x1b:
			if (code & 4)
				break;
			tell(dlg, 0x111, 2, (i64)handle(window_of(
			    GetDlgItem(dlg->t.h, 2))));
			return 1;
		}
	}
	translate(m);
	dispatch(m);
	return 1;
}
static W BOOL
IsDialogMessageW(HANDLE h, MSG *m)
{
	struct window *w = window_of(h);

	if (w == NULL || (m->hwnd != h && !IsChild(h, m->hwnd)))
		return 0;
	return dialog_key(w, m);
}

static W BOOL
GetWindowPlacement(HANDLE h, u8 *p)
{
	WINDOW(h);

	memset(p + 4, 0, 40);
	FIELD(u32, p, 8) = w->style & WS_VISIBLE ? 1 : 0;
	FIELD(RECT, p, 28) = w->r;
	return 1;
}
static W BOOL
SetWindowPlacement(HANDLE h, const u8 *p)
{
	const RECT *r = &FIELD(const RECT, p, 28);
	WINDOW(h);

	set_pos(w, NULL, r->left, r->top, r->right - r->left,
	    r->bottom - r->top, NOZORDER | NOACTIVATE);
	show_window(w, FIELD(u32, p, 8));
	return 1;
}

static W HANDLE
GetLastActivePopup(HANDLE h)
{
	struct window *w = window_of(h), *a = active();

	if (!w)
		return NULL;
	if (!w->owner && !(w->style & WS_CHILD) && a && a->owner == w)
		return a->t.h;
	return h;
}

static W BOOL
LockWindowUpdate(HANDLE h)
{
	struct window *w;
	LOCKED;

	if (h) {
		if (locked_window || !(w = window_of(h)))
			return 0;
		locked_window = w;
	} else {
		w = locked_window;
		locked_window = NULL;
		if (w)
			invalidate(w, NULL, 1, 1);
	}
	return 1;
}

static W BOOL
ChangeWindowMessageFilterEx(HANDLE h, u32 msg, u32 action, u32 *result)
{
	if (!window_of(h))
		return fail(BAD_WINDOW);
	if (action > 2 || (result && *result != 8))
		return fail(ERROR_INVALID_PARAMETER);
	/* There is no UIPI policy between processes to change. */
	return fail(ERROR_NOT_SUPPORTED);
}

static W HANDLE
GetThreadDesktop(u32 id)
{
	struct thread *t;
	LOCKED;

	for (t = threads; t; t = t->next)
		if (t->id == id)
			return desktop_handle();
	return fail(1444), NULL;
}

static W BOOL
GetUserObjectInformationW(HANDLE h, int which, void *out, u32 room, u32 *needed)
{
	const wc *s;
	u32 n;

	if (h != desktop_handle())
		return fail(ERROR_INVALID_HANDLE);
	if (which != 2 && which != 3)
		return fail(ERROR_NOT_SUPPORTED);
	s = which == 2 ? u"Default" : u"Desktop";
	n = (len16(s) + 1) * 2;
	if (needed)
		*needed = n;
	if (!out || room < n)
		return fail(ERROR_INSUFFICIENT_BUFFER);
	memcpy(out, s, n);
	return 1;
}

static W BOOL
GetComboBoxInfo(HANDLE h, u8 *out)
{
	struct window *w = window_of(h);
	RECT r;
	POINT p;

	if (!w || (cmpi16(w->class->name, u"ComboBox") &&
	    cmpi16(w->class->name, u"ComboBoxEx32")) || !out || *(u32 *)out != 64)
		return fail(ERROR_INVALID_PARAMETER);
	r = client(w);
	p = origin(w);
	shift(&r, p.x + root_of(w)->r.left, p.y + root_of(w)->r.top);
	FIELD(RECT, out, 4) = ((RECT){ r.left + 2, r.top + 2, r.right - 20, r.top + 20 });
	FIELD(RECT, out, 20) = ((RECT){ r.right - 20, r.top, r.right, r.top + 22 });
	FIELD(u32, out, 36) = w->style & WS_DISABLED ? 1 : 0;
	FIELD(HANDLE, out, 40) = h;
	FIELD(HANDLE, out, 48) = w->child ? w->child->t.h : h;
	FIELD(HANDLE, out, 56) = h;
	return 1;
}

static W int
CopyAcceleratorTableW(HANDLE h, u8 *out, int count)
{
	struct accel *a;
	LOCKED;

	if (!(a = thing_of(h, G_ACCEL)) || count < 0)
		return 0;
	if (!out)
		return a->n;
	count = MIN(a->n, count);
	memcpy(out, a->a, count * sizeof(a->a[0]));
	return count;
}

static W i64
DefFrameProcW(HANDLE frame, HANDLE mdi, u32 msg, u64 wp, i64 lp)
{
	struct window *client_ = window_of(mdi), *child;
	RECT area;

	if (client_ && client_->parent == window_of(frame)) {
		if (msg == 5 && wp != 1) {
			area = client(client_->parent);
			set_pos(client_, NULL, 0, 0, area.right, area.bottom,
			    NOZORDER | NOACTIVATE);
			return 0;
		}
		if (msg == 7) {
			set_focus(client_);
			return 0;
		}
		if (msg == 0x111 && !lp)
			for (child = client_->child; child; child = child->next)
				if (child->id == (u16)wp)
					return tell(client_, 0x222, (u64)child->t.h, 0);
	}
	return default_proc(frame, msg, wp, lp);
}

static W BOOL
TranslateMDISysAccel(HANDLE h, const MSG *msg)
{
	struct window *w = window_of(h), *child, *next, *last;

	if (!w || !msg || msg->message != 0x100 || !key_down(0x11))
		return 0;
	child = window_of((HANDLE)tell(w, 0x229, 0, 0));
	if (!child || child->parent != w)
		return 0;
	if (msg->wParam == 0x73) {	/* Ctrl+F4 */
		tell(child, 0x10, 0, 0);
		return 1;
	}
	if (msg->wParam != 9 && msg->wParam != 0x75)
		return 0;
	next = child->next ? child->next : w->child;
	if (key_down(0x10)) {
		for (last = w->child; last->next && last->next != child; last = last->next)
			continue;
		next = last;
	}
	if (next != child)
		tell(w, 0x222, (u64)next->t.h, 0);
	return 1;
}

static W i64
DefMDIChildProcW(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	if (w && w->parent && msg == 0x10)
		return tell(w->parent, 0x221, (u64)h, 0);
	return default_proc(h, msg, wp, lp);
}

const struct export window_exports[] = {
	F(IsMenu), F(ShowOwnedPopups), F(DefFrameProcW), F(DefMDIChildProcW), F(TranslateMDISysAccel),
	F(ChildWindowFromPointEx), F(GetLastActivePopup), F(LockWindowUpdate),
	F(ChangeWindowMessageFilterEx), F(GetThreadDesktop),
	F(GetUserObjectInformationW), F(CopyAcceleratorTableW), F(GetComboBoxInfo),
	{ "DefWindowProcW", default_proc }, F(DefWindowProcA),
	F(RegisterClassA), F(RegisterClassW), F(RegisterClassExA),
	F(RegisterClassExW), F(UnregisterClassA), F(UnregisterClassW),
	F(GetClassInfoW), F(GetClassInfoExW), F(GetClassNameA),
	F(GetClassNameW), F(CreateWindowExA), F(CreateWindowExW),
	F(DestroyWindow), F(ShowWindow), { "ShowWindowAsync", ShowWindow },
	F(UpdateWindow), F(IsWindow), F(IsWindowVisible), F(IsWindowEnabled),
	F(IsIconic), F(IsZoomed), F(IsWindowUnicode), F(EnableWindow),
	F(SetWindowPos), F(MoveWindow), F(BringWindowToTop),
	F(BeginDeferWindowPos), F(DeferWindowPos), F(EndDeferWindowPos),
	F(GetClientRect), F(GetWindowRect), F(ClientToScreen),
	F(ScreenToClient), F(MapWindowPoints), F(AdjustWindowRect),
	F(AdjustWindowRectEx), F(AdjustWindowRectExForDpi),
	F(SetWindowTextA), F(SetWindowTextW), F(GetWindowTextA),
	F(GetWindowTextW), F(GetWindowTextLengthA), F(GetWindowTextLengthW),
	F(GetParent), F(SetParent), F(GetAncestor), F(GetWindow),
	F(GetTopWindow), F(GetDesktopWindow), F(IsChild), F(GetDlgItem),
	F(GetDlgCtrlID), F(SetDlgItemTextA), F(SetDlgItemTextW),
	F(GetDlgItemTextA), F(GetDlgItemTextW), F(SendDlgItemMessageA),
	F(SendDlgItemMessageW), F(SetDlgItemInt), F(GetDlgItemInt),
	F(CheckDlgButton), F(IsDlgButtonChecked), F(CheckRadioButton),
	F(EnumChildWindows), F(EnumWindows), F(EnumThreadWindows),
	F(FindWindowExW), F(FindWindowA), F(FindWindowW), F(WindowFromPoint),
	F(ChildWindowFromPoint), F(GetWindowThreadProcessId),
	F(CallWindowProcA), F(CallWindowProcW), F(GetWindowLongA),
	F(GetWindowLongW), F(GetWindowLongPtrA), F(GetWindowLongPtrW),
	F(GetWindowWord), F(SetWindowLongA), F(SetWindowLongW),
	F(SetWindowLongPtrA), F(SetWindowLongPtrW), F(GetClassLongPtrW),
	{ "GetClassLongPtrA", GetClassLongPtrW },
	{ "GetClassLongW", GetClassLongPtrW },
	{ "GetClassLongA", GetClassLongPtrW }, F(SetClassLongPtrW),
	{ "SetClassLongPtrA", SetClassLongPtrW }, F(SetPropA), F(SetPropW),
	F(GetPropA), F(GetPropW), F(RemovePropA), F(RemovePropW),
	F(BeginPaint), F(EndPaint), F(GetDC), F(GetDCEx), F(GetWindowDC),
	F(ReleaseDC), F(WindowFromDC), F(InvalidateRect), F(InvalidateRgn),
	F(ValidateRect), F(ValidateRgn), F(GetUpdateRect), F(GetUpdateRgn),
	F(RedrawWindow), F(ScrollWindow),
	F(ScrollWindowEx), F(GetSysColor), F(GetSysColorBrush),
	F(GetSystemMetrics), F(GetSystemMetricsForDpi),
	F(SystemParametersInfoA), F(SystemParametersInfoW),
	F(GetDpiForSystem), F(GetDpiForWindow),
	F(MonitorFromWindow), F(MonitorFromPoint), F(MonitorFromRect),
	F(GetMonitorInfoW), { "GetMonitorInfoA", GetMonitorInfoW },
	F(EnumDisplayMonitors), F(SetRect), F(SetRectEmpty), F(CopyRect),
	F(IsRectEmpty), F(EqualRect), F(OffsetRect), F(InflateRect),
	F(IntersectRect), F(UnionRect), F(SubtractRect), F(PtInRect),
	F(FillRect), F(FrameRect), F(InvertRect), F(DrawFocusRect),
	F(DrawEdge), F(DrawFrameControl), F(OpenClipboard), F(CloseClipboard),
	F(AddClipboardFormatListener), F(RemoveClipboardFormatListener),
	F(EmptyClipboard), F(SetClipboardData), F(GetClipboardData),
	F(IsClipboardFormatAvailable), F(CountClipboardFormats),
	F(EnumClipboardFormats), F(GetClipboardSequenceNumber),
	F(GetClipboardOwner),
	F(RegisterClipboardFormatA), F(RegisterClipboardFormatW),
	{ "RegisterWindowMessageA", RegisterClipboardFormatA },
	{ "RegisterWindowMessageW", RegisterClipboardFormatW },
	F(CreateAcceleratorTableW),
	{ "CreateAcceleratorTableA", CreateAcceleratorTableW },
	F(DestroyAcceleratorTable), F(TranslateAcceleratorW),
	{ "TranslateAcceleratorA", TranslateAcceleratorW },
	F(GetNextDlgTabItem), F(GetNextDlgGroupItem), F(IsDialogMessageW),
	{ "IsDialogMessageA", IsDialogMessageW },
	F(LoadCursorW), F(LoadCursorA), F(GetCursor), F(SetCursor), F(DestroyCursor),
	F(GetWindowPlacement), F(SetWindowPlacement),
	END
};
