/*
 * user32: the controls that are windows themselves, BUTTON, STATIC and EDIT,
 * and the message box.  Flat, with an accent of blue; they draw with what
 * WM_CTLCOLOR... of their parent says.
 */
#include "gui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
void make_toolbar(void);
void make_listview(void);

#define ACCENT	0x0078d7
#define LOWORD(v)	((int)(u16)(v))
#define NOTIFY(w, code) \
	tell((w)->parent, 0x111, ((w)->id & 0xffff) | (code) << 16, \
	    (i64)(w)->t.h)

/* To draw in a control outside of WM_PAINT, or in it. */
struct canvas {
	struct dc *d;
	u8 ps[72];
	int paint;
};
static W HANDLE (*begin_paint)(HANDLE, u8 *);
static W BOOL (*end_paint)(HANDLE, const u8 *);

static void *
known(const char *name)
{
	const struct export *e;

	for (e = window_exports; e->name != NULL; e++)
		if (strcmp(e->name, name) == 0)
			return __UNCONST(e->addr);
	die("no %s", name);
}

/* The control's DC with its font and the colours the parent gives; the brush
 * for what is behind.  A DC in wp is one to draw on. */
static struct brush *
start(struct window *w, struct canvas *c, struct font *f, u32 msg, HANDLE dc)
{
	HANDLE b;
	struct brush *r;

	c->paint = dc == NULL;
	c->d = thing_of(dc != NULL ? dc : begin_paint(w->t.h, c->ps), G_DC);
	if (f != NULL)
		c->d->s.font = f;
	c->d->s.opaque = 0;
	b = (HANDLE)tell(w->parent, msg, (u64)c->d->t.h, (i64)w->t.h);
	if ((r = brush_of(b)) == NULL) {
		c->d->s.text = 0;
		r = sys_brush(msg == 0x133 ? 5 : 15);
	}
	return r;
}

static void
finish(struct window *w, struct canvas *c)
{
	if (c->paint)
		end_paint(w->t.h, c->ps);
}

static wc *
text_copy(struct window *w)
{
	size_t n = w->text != NULL ? len16(w->text) : 0;
	wc *s = calloc(n + 1, 2);

	if (s == NULL)
		die("out of memory");
	if (n > 0)
		memcpy(s, w->text, n * 2);
	return s;
}

static struct font *
font_from(u64 h)
{
	return thing_of((HANDLE)h, G_FONT);
}

/* ---- the marks of check boxes and radio buttons ---- */

/* A disc, smooth, by how far each pixel is from the middle. */
static void
disc(struct dc *d, int x, int y, int size, u32 c, u32 inside, int thick)
{
	int i, k, a, half = size * 8, r;
	LOCKED;

	if (!touch_dc(d))
		return;
	for (k = 0; k < size; k++)
		for (i = 0; i < size; i++) {
			int dx = i * 16 + 8 - half, dy = k * 16 + 8 - half;
			int px = x + i + d->ox, py = y + k + d->oy, n;
			i64 q = (i64)dx * dx + (i64)dy * dy;

			for (n = 0; n < d->eff.n; n++) {
				RECT *e = &d->eff.r[n];

				if (px >= e->left && px < e->right &&
				    py >= e->top && py < e->bottom)
					break;
			}
			if (n == d->eff.n)
				continue;
			for (r = 0; (i64)r * r < q; r++)
				;
			a = MAX(0, MIN(16, half - r + 8));
			mix_pixel(d->bm, px, py, c, a * 255 / 16);
			a = MAX(0, MIN(16, half - thick * 16 - r + 8));
			mix_pixel(d->bm, px, py, inside, a * 255 / 16);
		}
	damaged(d->win, &(RECT){ x + d->ox, y + d->oy, x + size + d->ox,
	    y + size + d->oy });
}

void
draw_mark(struct dc *d, const RECT *r, int round, int on, int off)
{
	int size = MIN(r->right - r->left, r->bottom - r->top);
	int x = r->left + (r->right - r->left - size) / 2;
	int y = r->top + (r->bottom - r->top - size) / 2, i;
	u32 c = off ? 0xcccccc : on ? ACCENT : 0x333333;

	if (round) {
		disc(d, x, y, size, c, 0xffffff, 1);
		if (on)
			disc(d, x + size / 4, y + size / 4,
			    size - size / 4 * 2, c, c, 0);
		return;
	}
	fill(d, &(RECT){ x, y, x + size, y + size }, on ? c : 0xffffff);
	frame(d, &(RECT){ x, y, x + size, y + size }, c);
	if (!on)
		return;
	for (i = 0; i < 2; i++) {
		line(d, x + size * 3 / 13, y + size * 6 / 13 + i,
		    x + size * 5 / 13, y + size * 8 / 13 + i, 0xffffff);
		line(d, x + size * 5 / 13, y + size * 8 / 13 + i,
		    x + size * 10 / 13 + 1, y + size * 3 / 13 - 1 + i,
		    0xffffff);
	}
}

/* ---- BUTTON ---- */

enum { B_CHECKED = 1, B_DOWN = 4, B_FOCUS = 8, B_HOT = 0x200 };
struct button { u32 state; struct font *font; int held; };

static int
kind_of(struct window *w)
{
	return w->style & 0xf;
}

static void
paint_button(struct window *w, struct button *b, HANDLE dc)
{
	struct canvas c;
	int kind = kind_of(w), off = (w->style & WS_DISABLED) != 0;
	int push = kind <= 1 || kind == 14 || kind == 15 ||
	    (w->style & 0x1000);
	struct brush *back;
	RECT r = client(w), t;
	wc *s = text_copy(w);
	u32 how;

	if (kind == 11) {			/* BS_OWNERDRAW */
		u8 i[64] = { 0 };

		c.paint = dc == NULL;
		c.d = thing_of(dc != NULL ? dc : begin_paint(w->t.h, c.ps),
		    G_DC);
		if (b->font != NULL)
			c.d->s.font = b->font;
		tell(w->parent, 0x135, (u64)c.d->t.h, (i64)w->t.h);
		FIELD(u32, i, 0) = 4;
		FIELD(u32, i, 4) = (u16)w->id;
		FIELD(u32, i, 12) = 1;
		FIELD(u32, i, 16) = (b->state & B_DOWN ? 1 : 0) |
		    (off ? 4 : 0) | (b->state & B_FOCUS ? 16 : 0);
		FIELD(HANDLE, i, 24) = w->t.h;
		FIELD(HANDLE, i, 32) = c.d->t.h;
		FIELD(RECT, i, 40) = r;
		tell(w->parent, 0x2b, (u16)w->id, (i64)i);
		finish(w, &c);
		free(s);
		return;
	}
	back = start(w, &c, b->font, kind == 7 ? 0x138 : push ? 0x135 : 0x138,
	    dc);
	if (kind != 7)
		fill_brush(c.d, &r, back);
	if (off)
		c.d->s.text = 0x838383;
	if (kind == 7) {			/* BS_GROUPBOX */
		int high, wide;

		use_font(c.d->s.font);
		high = c.d->s.font->ascent + c.d->s.font->descent;
		wide = text_width(c.d->s.font, s, len16(s));
		t = r;
		t.top += high / 2;
		frame(c.d, &t, 0xdcdcdc);
		if (s[0]) {
			t = (RECT){ 7, 0, 11 + wide, high };
			fill_brush(c.d, &t, back);
			t.left = 9;
			draw_text(c.d, s, -1, &t, DT_SINGLELINE);
		}
	} else if (push) {
		int down = b->state & (B_DOWN | B_CHECKED);

		fill(c.d, &r, off ? 0xcccccc : down ? 0xcce4f7 :
		    b->state & B_HOT ? 0xe5f1fb : 0xe1e1e1);
		frame(c.d, &r, off ? 0xbfbfbf : down ? 0x005499 :
		    (b->state & (B_FOCUS | B_HOT)) || kind == 1 ? ACCENT :
		    0xadadad);
		t = (RECT){ r.left + 3, r.top + 3, r.right - 3, r.bottom - 3 };
		if ((b->state & B_FOCUS) || kind == 1)
			frame(c.d, &(RECT){ 1, 1, r.right - 1, r.bottom - 1 },
			    off ? 0xbfbfbf : ACCENT);
		how = (w->style & 0x300) == 0x100 ? 0 :
		    (w->style & 0x300) == 0x200 ? DT_RIGHT : DT_CENTER;
		if (w->style & 0x2000) {	/* BS_MULTILINE */
			RECT m = t;
			int h = draw_text(c.d, s, -1, &m, how | DT_WORDBREAK |
			    DT_CALCRECT);

			t.top += MAX(0, (t.bottom - t.top - h) / 2);
			how |= DT_WORDBREAK;
		} else
			how |= DT_VCENTER | DT_SINGLELINE;
		draw_text(c.d, s, -1, &t, how);
	} else {
		int size = 13, y = (r.bottom - size) / 2;
		int round = kind == 4 || kind == 9;

		t = r;
		if (w->style & 0x20)		/* BS_RIGHTBUTTON */
			t.right -= size + 5;
		else
			t.left += size + 5;
		draw_mark(c.d, &(RECT){ w->style & 0x20 ? r.right - size : 0,
		    y, w->style & 0x20 ? r.right : size, y + size }, round,
		    (b->state & 3) == 1, off);
		if ((b->state & 3) == 2)
			fill(c.d, &(RECT){ 3, y + 3, 10, y + 10 }, ACCENT);
		draw_text(c.d, s, -1, &t, w->style & 0x2000 ? DT_WORDBREAK :
		    DT_VCENTER | DT_SINGLELINE);
		if ((b->state & B_FOCUS) && s[0]) {
			RECT f = t;

			draw_text(c.d, s, -1, &f, DT_CALCRECT | DT_SINGLELINE);
			y = (r.bottom - (f.bottom - f.top)) / 2;
			frame(c.d, &(RECT){ t.left - 2, y - 1,
			    MIN(t.right, f.right + 2),
			    y + f.bottom - f.top + 1 }, 0xb0b0b0);
		}
	}
	finish(w, &c);
	free(s);
}

static void
set_state(struct window *w, struct button *b, u32 state)
{
	if (state == b->state)
		return;
	b->state = state;
	invalidate(w, NULL, 0, 0);
}

/* The others of an automatic radio button's group go out. */
static void
only_one(struct window *w)
{
	struct window *c, *all[256];
	int n = 0, i;

	lock();
	for (c = w->parent->child; c != NULL; c = c->next) {
		if (c->style & WS_GROUP) {
			for (i = 0; i < n && all[i] != w; i++)
				;
			if (i < n)
				break;
			n = 0;
		}
		if (n < 256)
			all[n++] = c;
	}
	unlock(NULL);
	for (i = 0; i < n; i++)
		if (all[i] != w && control_proc(all[i]->proc) == w->proc &&
		    kind_of(all[i]) == 9)
			tell(all[i], 0xf1, 0, 0);
}

static void
click(struct window *w, struct button *b)
{
	HANDLE h = w->t.h;
	int now_ = b->state & 3;

	switch (kind_of(w)) {
	case 3: tell(w, 0xf1, !now_, 0); break;
	case 6: tell(w, 0xf1, (now_ + 1) % 3, 0); break;
	case 9:
		tell(w, 0xf1, 1, 0);
		only_one(w);
		break;
	}
	if (window_of(h) == w)
		NOTIFY(w, 0);
}

static W i64
button_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	struct button *b;
	RECT r;
	int in;

	if (w == NULL)
		return 0;
	if (msg == 0x81 && w->control == NULL &&
	    (w->control = calloc(1, sizeof(*b))) == NULL)
		die("out of memory");
	if ((b = w->control) == NULL)
		return default_proc(h, msg, wp, lp);
	switch (msg) {
	case 0x82:
		w->control = NULL;
		free(b);
		return 0;
	case 0x87:				/* WM_GETDLGCODE */
		return kind_of(w) == 1 ? 0x2010 : kind_of(w) == 0 ||
		    kind_of(w) == 11 ? 0x2020 : kind_of(w) == 7 ? 0x100 :
		    kind_of(w) == 4 || kind_of(w) == 9 ? 0x2040 : 0x2000;
	case 0x84:
		if (kind_of(w) == 7)
			return -1;		/* it is only a frame */
		break;
	case 0x0f: case 0x318:
		paint_button(w, b, (HANDLE)wp);
		return 0;
	case 0x14: return 1;
	case 0x0c:
		default_proc(h, msg, wp, lp);
		invalidate(w, NULL, 0, 0);
		if (kind_of(w) == 7)
			invalidate(w->parent, &w->r, 1, 1);
		return 1;
	case 0x0a:
		invalidate(w, NULL, 0, 0);
		return 0;
	case 0x30:
		b->font = font_from(wp);
		invalidate(w, NULL, 0, 0);
		return 0;
	case 0x31: return b->font != NULL ? (i64)b->font->t.h : 0;
	case 0x07:
		set_state(w, b, b->state | B_FOCUS);
		if (w->style & 0x4000)
			NOTIFY(w, 6);
		return 0;
	case 0x08:
		b->held = 0;
		set_state(w, b, b->state & ~(B_FOCUS | B_DOWN));
		if (w->style & 0x4000)
			NOTIFY(w, 7);
		return 0;
	case 0x201: case 0x203:
		set_focus(w);
		b->held = 1;
		set_state(w, b, b->state | B_DOWN);
		capture(w);
		if (msg == 0x203 && (w->style & 0x4000 || kind_of(w) == 11 ||
		    kind_of(w) == 4))
			NOTIFY(w, 5);
		return 0;
	case 0x200:
		r = client(w);
		in = (short)lp >= 0 && (short)(lp >> 16) >= 0 &&
		    (short)lp < r.right && (short)(lp >> 16) < r.bottom;
		watch_leave(w);
		set_state(w, b, (b->state & ~B_DOWN) | B_HOT |
		    (b->held && in ? B_DOWN : 0));
		return 0;
	case 0x2a3:
		set_state(w, b, b->state & ~B_HOT);
		return 0;
	case 0x202:
		if (!b->held)
			return 0;
		b->held = 0;
		in = b->state & B_DOWN;	/* WM_CAPTURECHANGED takes it away */
		capture(NULL);
		set_state(w, b, b->state & ~B_DOWN);
		if (in)
			click(w, b);
		return 0;
	case 0x215:
		b->held = 0;
		set_state(w, b, b->state & ~B_DOWN);
		return 0;
	case 0x100:
		if (wp == ' ' && !(lp >> 30 & 1))
			set_state(w, b, b->state | B_DOWN);
		return 0;
	case 0x101:
		if (wp == ' ' && (b->state & B_DOWN)) {
			set_state(w, b, b->state & ~B_DOWN);
			click(w, b);
		}
		return 0;
	case 0xf0: return b->state & 3;		/* BM_GETCHECK */
	case 0xf1:				/* BM_SETCHECK */
		if ((kind_of(w) == 4 || kind_of(w) == 9)) {
			if (wp)
				w->style |= WS_TABSTOP;
			else
				w->style &= ~WS_TABSTOP;
		}
		set_state(w, b, (b->state & ~3) | MIN(wp, 2));
		return 0;
	case 0xf2: return b->state;
	case 0xf3:
		set_state(w, b, (b->state & ~B_DOWN) | (wp ? B_DOWN : 0));
		return 0;
	case 0xf4:				/* BM_SETSTYLE */
		w->style = (w->style & ~0xf) | (wp & 0xf);
		invalidate(w, NULL, 0, 0);
		return 0;
	case 0xf5:				/* BM_CLICK */
		click(w, b);
		return 0;
	}
	return default_proc(h, msg, wp, lp);
}

/* ---- STATIC ---- */

static void
paint_static(struct window *w, HANDLE dc)
{
	struct canvas c;
	struct font *f = font_from(w->user_font);
	struct brush *back = start(w, &c, f, 0x138, dc);
	RECT r = client(w);
	int kind = w->style & 0x1f;
	wc *s = text_copy(w);
	static const u32 shade[] = { 0x696969, 0xa0a0a0, 0xffffff };

	if (kind == 3) {
		fill_brush(c.d, &r, back);
		if (w->control)
			DrawIconEx(c.d->t.h, 0, 0, w->control, 0, 0, 0,
			    NULL, 3);
	} else if (kind >= 4 && kind <= 6)
		fill(c.d, &r, shade[kind - 4]);
	else if (kind >= 7 && kind <= 9)
		frame(c.d, &r, shade[kind - 7]);
	else if (kind == 0x10)
		fill(c.d, &(RECT){ 0, 0, r.right, 1 }, 0xa0a0a0);
	else if (kind == 0x11)
		fill(c.d, &(RECT){ 0, 0, 1, r.bottom }, 0xa0a0a0);
	else if (kind == 0x12)
		frame(c.d, &r, 0xa0a0a0);
	else if (kind == 0x0e) {
		fill_brush(c.d, &r, back);
		if (w->picture != NULL)
			copy_bitmap(c.d, 0, 0, w->picture);
	} else if (kind == 0x0d) {
		u8 i[64] = { 0 };

		FIELD(u32, i, 0) = 5;
		FIELD(u32, i, 4) = (u16)w->id;
		FIELD(u32, i, 12) = 1;
		FIELD(HANDLE, i, 24) = w->t.h;
		FIELD(HANDLE, i, 32) = c.d->t.h;
		FIELD(RECT, i, 40) = r;
		tell(w->parent, 0x2b, (u16)w->id, (i64)i);
	} else {
		u32 how = kind == 1 ? DT_CENTER : kind == 2 ? DT_RIGHT : 0;

		fill_brush(c.d, &r, back);
		if (kind == 0x0b || (w->style & 0x200))
			how |= DT_SINGLELINE | (w->style & 0x200 ?
			    DT_VCENTER : 0);
		else if (kind != 0x0c && !(w->style & 0xc000))
			how |= DT_WORDBREAK;
		if (w->style & 0xc000)
			how |= DT_SINGLELINE | DT_END_ELLIPSIS;
		if (w->style & 0x80)
			how |= DT_NOPREFIX;
		if (w->style & WS_DISABLED)
			c.d->s.text = 0x838383;
		draw_text(c.d, s, -1, &r, how | DT_EXPANDTABS);
	}
	finish(w, &c);
	free(s);
}

static W i64
static_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	struct bitmap *was;

	if (w == NULL)
		return 0;
	switch (msg) {
	case 1:
		if ((w->style & 31) == 3 && FIELD(wc *, lp, 56))
			w->control = load_icon(w->module, FIELD(wc *, lp, 56),
			    32, 32, 0x8000);
		return 0;
	case 0x170: case 0x171:		/* STM_SETICON, STM_GETICON */
		if ((w->style & 31) == 3) {
			HANDLE old = w->control;
			if (msg == 0x170) {
				w->control = (HANDLE)wp;
				invalidate(w, NULL, 0, 0);
			}
			return (i64)old;
		}
		return 0;
	case 0x0f: case 0x318:
		paint_static(w, (HANDLE)wp);
		return 0;
	case 0x14: return 1;
	case 0x84: return w->style & 0x100 ? 1 : -1;	/* SS_NOTIFY */
	case 0x87: return 0x100;
	case 0x0c:
		default_proc(h, msg, wp, lp);
		invalidate(w, NULL, 0, 0);
		return 1;
	case 0x0a:
		invalidate(w, NULL, 0, 0);
		return 0;
	case 0x30:
		w->user_font = wp;
		invalidate(w, NULL, 0, 0);
		return 0;
	case 0x31: return w->user_font;
	case 0x172:				/* STM_SETIMAGE */
		if (wp == 1)
			return static_proc(h, 0x170, lp, 0);
		was = w->picture;
		w->picture = thing_of((HANDLE)lp, G_BITMAP);
		if (w->picture != NULL && !(w->style & 0x240))
			set_pos(w, NULL, 0, 0, w->picture->w + 2 * w->edge,
			    w->picture->h + 2 * w->edge, 0x16);
		invalidate(w, NULL, 0, 0);
		return was != NULL ? (i64)was->t.h : 0;
	case 0x173:
		if (wp == 1)
			return (i64)w->control;
		return w->picture != NULL ? (i64)w->picture->t.h : 0;
	case 0x201:
		NOTIFY(w, 0);
		return 0;
	case 0x203:
		NOTIFY(w, 1);
		return 0;
	}
	return default_proc(h, msg, wp, lp);
}

/* ---- EDIT ---- */

/*
 * The text is one array with \r\n between lines, as the program gave it.
 * Lines on the screen are found anew whenever it changes: line[i] is where
 * each begins.
 */
struct edit {
	wc *s;
	int n, room;
	int from, to;		/* what is chosen; `to' is where the caret is */
	int top, left;		/* the first line and the first pixel */
	int *line, lines, line_room;
	int limit, changed, held, margin, margin_right;
	int want;		/* the caret's x while it goes up and down */
	int caret_on;
	struct font *font;
	wc secret;
	wc *old;		/* what undo brings back */
	int old_n, old_from, old_to;
	int typing;		/* the last change was one more letter */
};
#define MANY(w)	((w)->style & 4)		/* ES_MULTILINE */
#define WRAPS(w) (MANY(w) && !((w)->style & (0x80 | WS_HSCROLL)))

static struct font *
edit_font(struct edit *e)
{
	struct font *f = e->font != NULL ? e->font : stock_font(13);

	use_font(f);
	return f;
}
static int
line_high(struct edit *e)
{
	struct font *f = edit_font(e);

	return f->ascent + f->descent;
}

/* The width of n characters from s; a tab goes to every eighth place. */
static int
wide(struct edit *e, const wc *s, int n)
{
	struct font *f = edit_font(e);
	int i, from = 0, x = 0, tab = 8 * f->average;

	if (e->secret)
		return n * text_width(f, &e->secret, 1);
	for (i = 0; i <= n; i++)
		if (i == n || s[i] == '\t') {
			x += text_width(f, s + from, i - from);
			if (i < n)
				x = (x / tab + 1) * tab;
			from = i + 1;
		}
	return x;
}

static RECT
text_area(struct window *w, struct edit *e)
{
	RECT r = client(w);

	r.left += 3 + e->margin;
	r.right -= 3 + e->margin_right;
	r.top += 2;
	r.bottom -= 1;
	if (!MANY(w))
		r.top = MAX(r.top, (client(w).bottom - line_high(e)) / 2);
	return r;
}

static int
line_end(struct edit *e, int i)
{
	int end = i + 1 < e->lines ? e->line[i + 1] : e->n;

	if (i + 1 < e->lines && end > e->line[i] && e->s[end - 1] == '\n') {
		end--;
		if (end > e->line[i] && e->s[end - 1] == '\r')
			end--;
	}
	return end;
}

static void
add_line(struct edit *e, int at)
{
	if (e->lines == e->line_room) {
		e->line_room = e->line_room * 2 + 64;
		if ((e->line = realloc(e->line, e->line_room *
		    sizeof(int))) == NULL)
			die("out of memory");
	}
	e->line[e->lines++] = at;
}

static void
find_lines(struct window *w, struct edit *e)
{
	RECT r = text_area(w, e);
	int room = r.right - r.left, i, from = 0, space;

	e->lines = 0;
	add_line(e, 0);
	if (!MANY(w))
		return;
	for (i = 0; i < e->n; i++) {
		if (e->s[i] == '\n') {
			add_line(e, from = i + 1);
			continue;
		}
		if (!WRAPS(w) || e->s[i] == '\r' || i == from ||
		    room < 20 || (i - from) * 3 < room / 8 ||
		    wide(e, e->s + from, i + 1 - from) <= room)
			continue;
		for (space = i; space > from && e->s[space - 1] != ' '; space--)
			;
		if (e->s[i] == ' ')
			continue;	/* spaces hang over the edge */
		from = space > from ? space : i;
		add_line(e, from);
		i = from;
	}
}

static int
line_of(struct edit *e, int at)
{
	int i;

	for (i = e->lines - 1; i > 0 && e->line[i] > at; i--)
		;
	return i;
}

static int
start_x(struct window *w, struct edit *e, int i)
{
	RECT r = text_area(w, e);
	int free_ = r.right - r.left -
	    wide(e, e->s + e->line[i], line_end(e, i) - e->line[i]);

	if ((w->style & 3) == 1)
		return r.left + MAX(0, free_ / 2) - e->left;
	if ((w->style & 3) == 2)
		return r.left + MAX(0, free_) - e->left;
	return r.left - e->left;
}

static POINT
place_of(struct window *w, struct edit *e, int at)
{
	int i = line_of(e, at);
	RECT r = text_area(w, e);

	return (POINT){ start_x(w, e, i) + wide(e, e->s + e->line[i],
	    MIN(at, line_end(e, i)) - e->line[i]),
	    r.top + (i - e->top) * line_high(e) };
}

static int
at_place(struct window *w, struct edit *e, int x, int y)
{
	RECT r = text_area(w, e);
	int i = e->top + (y >= r.top ? (y - r.top) / line_high(e) :
	    -((r.top - y) / line_high(e) + 1)), k, end, was, now_;

	i = MAX(0, MIN(e->lines - 1, i));
	x -= start_x(w, e, i);
	end = line_end(e, i);
	for (was = 0, k = e->line[i]; k < end; k++, was = now_) {
		now_ = wide(e, e->s + e->line[i], k + 1 - e->line[i]);
		if (x < (was + now_) / 2)
			break;
	}
	return k;
}

static void
paint_edit(struct window *w, struct edit *e, HANDLE dc)
{
	struct canvas c;
	int off = (w->style & WS_DISABLED) != 0;
	struct brush *back = start(w, &c, e->font, off || (w->style & 0x800) ?
	    0x138 : 0x133, dc);
	RECT all = client(w), r = text_area(w, e), q;
	int high = line_high(e), i, k, x, y, lo = MIN(e->from, e->to);
	int hi = MAX(e->from, e->to), seen = focused() == w ||
	    (w->style & 0x100);
	u32 color = off ? 0x838383 : c.d->s.text;
	LOCKED;

	fill_brush(c.d, &all, back);
	q = r;
	q.left -= 1;
	q.right += 1;
	q.bottom = all.bottom;
	clip_dc(c.d, &q);
	for (i = e->top; i < e->lines; i++) {
		int end = line_end(e, i), from;

		y = r.top + (i - e->top) * high;
		if (y >= all.bottom)
			break;
		if (seen && hi > lo && hi > e->line[i] && lo <= end) {
			int a = MAX(lo, e->line[i]), b = MIN(hi, end);

			q = (RECT){ start_x(w, e, i) + wide(e, e->s +
			    e->line[i], a - e->line[i]), y, 0, y + high };
			q.right = start_x(w, e, i) + wide(e, e->s + e->line[i],
			    MAX(a, b) - e->line[i]) + (hi > end ? 4 : 0);
			fill(c.d, &q, ACCENT);
		}
		/* Pieces of one colour, with no tab in them. */
		for (from = k = e->line[i]; k <= end; k++) {
			int turn = seen && hi > lo && (k == lo || k == hi);

			if (k < end && e->s[k] != '\t' && !turn)
				continue;
			if (k > from) {
				x = start_x(w, e, i) + wide(e, e->s +
				    e->line[i], from - e->line[i]);
				c.d->s.text = seen && from >= lo &&
				    from < hi ? 0xffffff : color;
				if (e->secret) {
					int j;

					for (j = from; j < k; j++)
						text_at(c.d, x + wide(e,
						    e->s, j - from), y,
						    &e->secret, 1);
				} else
					text_at(c.d, x, y, e->s + from,
					    k - from);
			}
			from = k < end && e->s[k] == '\t' ? k + 1 : k;
		}
	}
	c.d->clipped = 0;
	c.d->stale = 1;
	unlock(NULL);
	finish(w, &c);
	lock();
}

static void
move_caret(struct window *w, struct edit *e)
{
	POINT p;

	if (focused() != w || !e->caret_on)
		return;
	p = place_of(w, e, e->to);
	put_caret(w, p.x, p.y);
}

/* Bring the caret into sight. */
static void
follow(struct window *w, struct edit *e)
{
	RECT r = text_area(w, e);
	int i = line_of(e, e->to), rows = MAX(1, (r.bottom - r.top) /
	    line_high(e)), top = e->top, left = e->left, x, room;

	if (MANY(w)) {
		if (i < e->top)
			e->top = i;
		if (i >= e->top + rows)
			e->top = i - rows + 1;
	}
	room = r.right - r.left;
	if (!WRAPS(w) && (w->style & 3) == 0) {
		x = place_of(w, e, e->to).x - r.left + e->left;
		if (x < e->left)
			e->left = MAX(0, x - room / 4);
		if (x > e->left + room)
			e->left = x - room + (e->to < e->n ? room / 4 : 0);
	}
	if (e->top != top || e->left != left)
		invalidate(w, NULL, 0, 0);
	move_caret(w, e);
}

static void
choose(struct window *w, struct edit *e, int from, int to)
{
	if (from == e->from && to == e->to)
		return;
	e->from = from;
	e->to = to;
	invalidate(w, NULL, 0, 0);
	follow(w, e);
}

static void
remember(struct edit *e)
{
	free(e->old);
	if ((e->old = malloc((e->n + 1) * 2)) == NULL)
		die("out of memory");
	memcpy(e->old, e->s, e->n * 2);
	e->old_n = e->n;
	e->old_from = e->from;
	e->old_to = e->to;
}

static void
grow(struct edit *e, int n)
{
	if (n + 1 <= e->room)
		return;
	e->room = n * 2 + 32;
	if ((e->s = realloc(e->s, e->room * 2)) == NULL)
		die("out of memory");
}

/* Put s where the choice is; kind says what undo takes with it. */
static void
replace(struct window *w, struct edit *e, const wc *s, int n, int typing)
{
	int lo = MIN(e->from, e->to), hi = MAX(e->from, e->to), i;
	HANDLE h = w->t.h;

	if (!MANY(w))
		for (i = 0; i < n; i++)
			if (s[i] == '\r' || s[i] == '\n')
				n = i;
	if (e->n - (hi - lo) + n > e->limit) {
		n = MAX(0, e->limit - e->n + hi - lo);
		NOTIFY(w, 0x501);
		if (window_of(h) != w)
			return;
	}
	if (n == 0 && hi == lo)
		return;
	if (!typing || !e->typing)
		remember(e);
	e->typing = typing;
	grow(e, e->n - (hi - lo) + n);
	memmove(e->s + lo + n, e->s + hi, (e->n - hi) * 2);
	for (i = 0; i < n; i++)
		e->s[lo + i] = w->style & 8 ? upper16(s[i]) :
		    w->style & 0x10 ? lower16(s[i]) : s[i];
	e->n += n - (hi - lo);
	e->s[e->n] = 0;
	e->from = e->to = lo + n;
	e->changed = 1;
	find_lines(w, e);
	follow(w, e);
	NOTIFY(w, 0x400);
	if (window_of(h) != w)
		return;
	invalidate(w, NULL, 0, 0);
	NOTIFY(w, 0x300);
}

static void
undo(struct window *w, struct edit *e)
{
	wc *s = e->old;
	int n = e->old_n, from = e->old_from, to = e->old_to;

	if (s == NULL)
		return;
	e->old = NULL;
	remember(e);
	free(e->s);
	e->s = s;
	e->n = n;
	e->room = n + 1;
	e->s[n] = 0;
	e->from = from;
	e->to = to;
	e->typing = 0;
	find_lines(w, e);
	invalidate(w, NULL, 0, 0);
	follow(w, e);
	NOTIFY(w, 0x400);
	NOTIFY(w, 0x300);
}

static void
copy(struct edit *e)
{
	int lo = MIN(e->from, e->to), hi = MAX(e->from, e->to);

	if (hi > lo && !e->secret)
		put_clipboard(e->s + lo, hi - lo);
}

/* One step to a side; \r\n is one, and so are the halves of a pair. */
static int
step(struct edit *e, int at, int by)
{
	at = MAX(0, MIN(e->n, at + by));
	if (at > 0 && at < e->n && ((e->s[at - 1] == '\r' &&
	    e->s[at] == '\n') || (e->s[at] & 0xfc00) == 0xdc00))
		at += by;
	return at;
}
static int
word(struct edit *e, int at, int by)
{
#define GAP(i)	(e->s[i] == ' ' || e->s[i] == '\t' || e->s[i] == '\r' || \
		    e->s[i] == '\n')
	if (by < 0) {
		while (at > 0 && GAP(at - 1))
			at--;
		while (at > 0 && !GAP(at - 1))
			at--;
	} else {
		while (at < e->n && !GAP(at))
			at++;
		while (at < e->n && GAP(at))
			at++;
	}
	return at;
}

static void
edit_key(struct window *w, struct edit *e, int vk)
{
	int shift_ = key_down(0x10), ctrl = key_down(0x11), i, to = e->to;
	int fixed = (w->style & 0x800) != 0, rows;
	RECT r = text_area(w, e);
	POINT p;

	rows = MAX(1, (r.bottom - r.top) / line_high(e) - 1);
	e->typing &= vk != 0x25 && vk != 0x27 && vk != 0x26 && vk != 0x28;
	switch (vk) {
	case 0x25:
		to = !shift_ && e->from != e->to && !ctrl ?
		    MIN(e->from, e->to) : ctrl ? word(e, to, -1) :
		    step(e, to, -1);
		break;
	case 0x27:
		to = !shift_ && e->from != e->to && !ctrl ?
		    MAX(e->from, e->to) : ctrl ? word(e, to, 1) :
		    step(e, to, 1);
		break;
	case 0x26: case 0x28: case 0x21: case 0x22:
		if (!MANY(w))
			return;
		p = place_of(w, e, to);
		if (e->want >= 0)
			p.x = e->want;
		i = (vk == 0x26 ? -1 : vk == 0x28 ? 1 : vk == 0x21 ? -rows :
		    rows) * line_high(e);
		to = at_place(w, e, p.x, p.y + i + line_high(e) / 2);
		choose(w, e, shift_ ? e->from : to, to);
		e->want = p.x;
		return;
	case 0x24: to = ctrl ? 0 : e->line[line_of(e, to)]; break;
	case 0x23: to = ctrl ? e->n : line_end(e, line_of(e, to)); break;
	case 0x2e:
		if (fixed)
			return;
		if (shift_ && e->from != e->to)
			copy(e);
		else if (e->from == e->to)
			e->to = ctrl ? word(e, to, 1) : step(e, to, 1);
		replace(w, e, NULL, 0, 0);
		return;
	case 0x2d:
		if (ctrl)
			copy(e);
		else if (shift_)
			tell(w, 0x302, 0, 0);
		return;
	default: return;
	}
	e->want = -1;
	choose(w, e, shift_ ? e->from : to, to);
}

static void
edit_char(struct window *w, struct edit *e, wc c)
{
	int fixed = (w->style & 0x800) != 0;

	e->want = -1;
	switch (c) {
	case 1: choose(w, e, 0, e->n); return;
	case 3: copy(e); return;
	case 0x16: tell(w, 0x302, 0, 0); return;
	case 0x18: tell(w, 0x300, 0, 0); return;
	case 0x1a: tell(w, 0x304, 0, 0); return;
	case '\b':
	case 0x7f:
		if (fixed)
			return;
		if (e->from == e->to)
			e->from = c == 0x7f ? word(e, e->to, -1) :
			    step(e, e->to, -1);
		replace(w, e, NULL, 0, 0);
		return;
	case '\r':
	case '\n':
		if (MANY(w) && !fixed)
			replace(w, e, u"\r\n", 2, 0);
		return;
	case '\t':
		if (!MANY(w))
			return;
		break;
	default:
		if (c < ' ')
			return;
	}
	if (fixed || ((w->style & 0x2000) && (c < '0' || c > '9')))
		return;
	replace(w, e, &c, 1, 1);
}

static W i64
edit_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	struct edit *e;
	const wc *s;
	int i, n;

	if (w == NULL)
		return 0;
	if (msg == 0x81 && w->control == NULL) {
		if ((e = w->control = calloc(1, sizeof(*e))) == NULL)
			die("out of memory");
		e->limit = MANY(w) ? 0x7ffffffe : 32766;
		e->want = -1;
		e->secret = w->style & 0x20 ? 0x25cf : 0;
		grow(e, 0);
		s = FIELD(wc *, lp, 56);
		if ((u64)s >= 0x10000) {
			n = len16(s);
			grow(e, n);
			memcpy(e->s, s, n * 2);
			e->n = n;
		}
		e->s[e->n] = 0;
		add_line(e, 0);
		return 1;
	}
	if ((e = w->control) == NULL)
		return default_proc(h, msg, wp, lp);
	switch (msg) {
	case 0x82:
		w->control = NULL;
		free(e->s);
		free(e->old);
		free(e->line);
		free(e);
		return 0;
	case 0x01: find_lines(w, e); return 0;
	case 0x05:
		find_lines(w, e);
		invalidate(w, NULL, 0, 0);
		follow(w, e);
		return 0;
	case 0x0f: case 0x318: paint_edit(w, e, (HANDLE)wp); return 0;
	case 0x14: return 1;
	case 0x0a: invalidate(w, NULL, 0, 0); return 0;
	case 0x87: return 0x89 | (MANY(w) ? 4 : 0);
	case 0x0c:
		s = lp != 0 ? (wc *)lp : u"";
		n = len16(s);
		grow(e, n);
		memcpy(e->s, s, n * 2);
		e->s[e->n = n] = 0;
		e->from = e->to = e->top = e->left = e->changed = 0;
		free(e->old);
		e->old = NULL;
		find_lines(w, e);
		invalidate(w, NULL, 0, 0);
		move_caret(w, e);
		if (!MANY(w)) {
			NOTIFY(w, 0x400);
			NOTIFY(w, 0x300);
		}
		return 1;
	case 0x0d:
		if (wp == 0)
			return 0;
		n = MIN(e->n, (int)MIN(wp, 0x7fffffff) - 1);
		memcpy((wc *)lp, e->s, n * 2);
		((wc *)lp)[n] = 0;
		return n;
	case 0x0e: return e->n;
	case 0x30:
		e->font = font_from(wp);
		find_lines(w, e);
		invalidate(w, NULL, 0, 0);
		if (focused() == w) {
			tell(w, 8, 0, 0);
			tell(w, 7, 0, 0);
		}
		return 0;
	case 0x31: return e->font != NULL ? (i64)e->font->t.h : 0;
	case 0x07:
		new_caret(w, 1, line_high(e));
		e->caret_on = 1;
		move_caret(w, e);
		draw_caret(w);
		if (e->from != e->to)
			invalidate(w, NULL, 0, 0);
		w->nc = w->edge != 0;
		invalidate(w, NULL, 0, 0);
		NOTIFY(w, 0x100);
		return 0;
	case 0x08:
		e->caret_on = 0;
		new_caret(NULL, 0, 0);
		w->nc = w->edge != 0;
		invalidate(w, NULL, 0, 0);
		NOTIFY(w, 0x200);
		return 0;
	case 0x201:
		set_focus(w);
		capture(w);
		e->held = 1;
		e->typing = 0;
		e->want = -1;
		i = at_place(w, e, (short)lp, (short)(lp >> 16));
		choose(w, e, wp & 4 ? e->from : i, i);
		move_caret(w, e);
		return 0;
	case 0x203:
		i = e->to;
		choose(w, e, word(e, i < e->n ? i + 1 : i, -1),
		    word(e, i, 1));
		return 0;
	case 0x200:
		if (e->held)
			choose(w, e, e->from, at_place(w, e, (short)lp,
			    (short)(lp >> 16)));
		return 0;
	case 0x202:
		if (e->held)
			capture(NULL);
		e->held = 0;
		return 0;
	case 0x215: e->held = 0; return 0;
	case 0x20a:
		if (!MANY(w))
			break;
		tell(w, 0xb6, 0, -(short)(wp >> 16) / 40);
		return 0;
	case 0x100: edit_key(w, e, wp); return 0;
	case 0x102: edit_char(w, e, wp); return 0;
	case 0x300: copy(e);				/* WM_CUT */
		/* FALLTHROUGH */
	case 0x303:					/* WM_CLEAR */
		if (!(w->style & 0x800))
			replace(w, e, NULL, 0, 0);
		return 0;
	case 0x301: copy(e); return 0;
	case 0x302:
		if ((s = get_clipboard()) != NULL && !(w->style & 0x800))
			replace(w, e, s, len16(s), 0);
		return 0;
	case 0xc7: case 0x304: undo(w, e); return 1;
	case 0xc6: return e->old != NULL;
	case 0xcd: free(e->old); e->old = NULL; return 0;
	case 0xb0:					/* EM_GETSEL */
		i = MIN(e->from, e->to);
		n = MAX(e->from, e->to);
		if (wp != 0)
			*(u32 *)wp = i;
		if (lp != 0)
			*(u32 *)lp = n;
		return i > 65535 || n > 65535 ? -1 : i | n << 16;
	case 0xb1:					/* EM_SETSEL */
		if ((int)wp == -1)
			choose(w, e, e->to, e->to);
		else
			choose(w, e, MIN((int)wp, e->n), lp < 0 || lp > e->n ?
			    e->n : lp);
		return 0;
	case 0xb6:					/* EM_LINESCROLL */
		i = MAX(0, MIN(e->lines - 1, e->top + (int)lp));
		if (i != e->top) {
			e->top = i;
			invalidate(w, NULL, 0, 0);
			move_caret(w, e);
		}
		return 1;
	case 0xb7: follow(w, e); return 1;
	case 0xb8: return e->changed;
	case 0xb9: e->changed = wp != 0; return 0;
	case 0xba: return e->lines;
	case 0xbb:					/* EM_LINEINDEX */
		i = (int)wp == -1 ? line_of(e, e->to) : (int)wp;
		return i < e->lines ? e->line[i] : -1;
	case 0xc1:					/* EM_LINELENGTH */
		i = (int)wp == -1 ? line_of(e, MIN(e->from, e->to)) :
		    line_of(e, wp);
		return line_end(e, i) - e->line[i];
	case 0xc2:					/* EM_REPLACESEL */
		s = lp != 0 ? (wc *)lp : u"";
		replace(w, e, s, len16(s), 0);
		return 0;
	case 0xc4:					/* EM_GETLINE */
		if ((int)wp >= e->lines)
			return 0;
		n = MIN(line_end(e, wp) - e->line[wp], *(u16 *)lp);
		memcpy((wc *)lp, e->s + e->line[wp], n * 2);
		return n;
	case 0xc5:
		e->limit = wp == 0 ? 0x7ffffffe : MIN(wp, 0x7ffffffe);
		return 0;
	case 0xd5: return e->limit;
	case 0xc9:					/* EM_LINEFROMCHAR */
		return line_of(e, (int)wp == -1 ? MIN(e->from, e->to) :
		    (int)wp);
	case 0xcc:
		e->secret = wp;
		invalidate(w, NULL, 0, 0);
		return 1;
	case 0xd2: return e->secret;
	case 0xce: return e->top;
	case 0xcf:
		w->style = wp ? w->style | 0x800 : w->style & ~0x800;
		invalidate(w, NULL, 0, 0);
		return 1;
	case 0xd3:					/* EM_SETMARGINS */
		if (wp & 1)
			e->margin = MIN(LOWORD(lp), 500);
		if (wp & 2)
			e->margin_right = MIN(LOWORD(lp >> 16), 500);
		find_lines(w, e);
		invalidate(w, NULL, 0, 0);
		return 0;
	case 0xd4: return e->margin | e->margin_right << 16;
	case 0xd6: {
		POINT p = place_of(w, e, wp);

		return LOWORD(p.x) | (u32)LOWORD(p.y) << 16;
	}
	case 0xd7:
		i = at_place(w, e, (short)lp, (short)(lp >> 16));
		return LOWORD(i) | (u32)LOWORD(line_of(e, i)) << 16;
	}
	return default_proc(h, msg, wp, lp);
}

/* ---- LISTBOX and the non-editable COMBOBOX ---- */

struct item { wc *text; i64 data; int selected; };
struct choices {
	struct item *items;
	int count, sel, top, row;
	int combo, open, height, saved, vertical, multiple;
	HANDLE edit, images;
};

static void
clear_items(struct choices *l)
{
	while (l->count)
		free(l->items[--l->count].text);
	free(l->items);
	l->items = NULL;
	l->sel = -1;
	l->top = 0;
}

static int
find_item(struct choices *l, int from, const wc *s, int exact)
{
	int i, j, k;

	if (!s || from < -1 || from >= l->count)
		return -1;
	for (i = 1; i <= l->count; i++) {
		const wc *p;
		j = (from + i) % l->count;
		p = l->items[j].text;
		for (k = 0; s[k] && upper16(s[k]) == upper16(p[k]); k++)
			;
		if (!s[k] && (!exact || !p[k]))
			return j;
	}
	return -1;
}

static int
insert_item(struct choices *l, int i, const wc *s, int sort)
{
	struct item *v;
	wc *p;
	size_t size;

	if (!s || i < -1 || i > l->count)
		return -1;
	if (i == -1)
		i = l->count;
	if (sort)
		while (i && cmpi16(l->items[i - 1].text, s) > 0)
			i--;
	size = (len16(s) + 1) * 2;
	if (!(p = malloc(size)))
		return -2;
	if (!(v = realloc(l->items, (l->count + 1UL) * sizeof(*v)))) {
		free(p);
		return -2;
	}
	memcpy(p, s, size);
	memmove(v + i + 1, v + i, (l->count - i) * sizeof(*v));
	v[i] = (struct item){ p, 0, 0 };
	l->items = v;
	l->count++;
	if (l->sel >= i)
		l->sel++;
	return i;
}

static int
rows(struct window *w, struct choices *l)
{
	return MAX(1, (client(w).bottom - (l->combo ? l->row + 4 : 0)) / l->row);
}

static void
choices_changed(struct window *w, struct choices *l, int follow)
{
	int page = rows(w, l);

	if (follow && l->sel >= 0)
		l->top = MIN(l->sel, MAX(l->top, l->sel - page + 1));
	l->top = MAX(0, MIN(l->top, l->count - page));
	if (l->combo) {
		const wc *s = l->sel < 0 ? u"" : l->items[l->sel].text;
		default_proc(w->t.h, 0x0c, 0, (i64)s);
	} else if (l->vertical) {
		int info[] = { 28, 7, 0, MAX(0, l->count - 1), page, l->top, 0 };
		SetScrollInfo(w->t.h, 1, info, 1);
	}
	invalidate(w, NULL, 0, 0);
}

static void
paint_choices(struct window *w, HANDLE dc)
{
	struct canvas c;
	struct choices *l = w->control;
	RECT r = client(w), q;
	HANDLE h = w->t.h;
	struct brush *b = start(w, &c, font_from(w->user_font), 0x134, dc);
	int i, y = 0;

	if (window_of(h) != w)
		return;
	fill_brush(c.d, &r, b);
	if (l->combo) {
		y = l->row + 4;
		q = (RECT){ 0, 0, r.right, y };
		frame(c.d, &q, focused() == w ? ACCENT : 0x888888);
		q = (RECT){ r.right - 20, 1, r.right - 1, y - 1 };
		for (i = 0; i < 4; i++)
			line(c.d, r.right - 14 + i, y / 2 - 2 + i,
			    r.right - 6 - i, y / 2 - 2 + i, 0x444444);
		q.left = 4;
		q.right -= 20;
		if (l->sel >= 0)
			draw_text(c.d, l->items[l->sel].text, -1, &q,
			    DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
	}
	for (i = l->top; (!l->combo || l->open) && i < l->count &&
	    y < r.bottom; i++, y += l->row) {
		q = (RECT){ 0, y, r.right, y + l->row };
		if (l->multiple ? l->items[i].selected : i == l->sel)
			fill(c.d, &q, ACCENT);
		c.d->s.text = (l->multiple ? l->items[i].selected : i == l->sel) ? 0xffffff : 0;
		q.left += 3;
		draw_text(c.d, l->items[i].text, -1, &q,
		    DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
	}
	finish(w, &c);
}

static void
dropdown(struct window *w, int open, int accept)
{
	struct choices *l = w->control;
	HANDLE h = w->t.h;

	if (!l->combo || open == l->open)
		return;
	w->overlay = l->open = open;
	if (open)
		l->saved = l->sel;
	else if (!accept)
		l->sel = l->saved < l->count ? l->saved : -1;
	set_pos(w, NULL, 0, 0, w->r.right - w->r.left,
	    open ? l->height : l->row + 4, 0x12);
	if (window_of(h) != w)
		return;
	choices_changed(w, l, 1);
	if (!open)
		NOTIFY(w, (accept ? 9 : 10));
	if (window_of(h) == w)
		NOTIFY(w, (open ? 7 : 8));
}

/* Map the corresponding CB_ messages onto the LB_ operations. */
static u32
list_message(u32 msg)
{
	switch (msg) {
	case 0x143: return 0x180;	/* ADDSTRING */
	case 0x144: return 0x182;	/* DELETESTRING */
	case 0x146: return 0x18b;	/* GETCOUNT */
	case 0x147: return 0x188;	/* GETCURSEL */
	case 0x148: return 0x189;	/* GETLBTEXT */
	case 0x149: return 0x18a;	/* GETLBTEXTLEN */
	case 0x14a: return 0x181;	/* INSERTSTRING */
	case 0x14b: return 0x184;	/* RESETCONTENT */
	case 0x14c: return 0x18f;	/* FINDSTRING */
	case 0x14d: return 0x18c;	/* SELECTSTRING */
	case 0x14e: return 0x186;	/* SETCURSEL */
	case 0x150: return 0x199;	/* GETITEMDATA */
	case 0x151: return 0x19a;	/* SETITEMDATA */
	case 0x153: return 0x1a1;	/* GETITEMHEIGHT */
	case 0x158: return 0x1a2;	/* FINDSTRINGEXACT */
	case 0x15b: return 0x18e;	/* GETTOPINDEX */
	case 0x15c: return 0x197;	/* SETTOPINDEX */
	default: return msg;
	}
}

static W i64
choices_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	struct choices *l = w->control;
	int combo, i = (int)wp, n, y, result = 0;

	if (msg == 1) {
		l = w->control = calloc(1, sizeof(*l));
		if (!l)
			return -1;
		l->combo = cmpi16(w->class->name, u"ListBox") != 0;
		l->multiple = !l->combo && (w->style & 0x808);
		if (w->style & (l->combo ? 0x30 : 0x2030))
			unsupported("CreateWindow: owner-drawn or virtual list");
		l->sel = -1;
		l->row = 18;
		l->height = MAX(w->r.bottom - w->r.top, 42);
		l->vertical = w->style & WS_VSCROLL;
		if (l->combo) {
			w->style &= ~(WS_VSCROLL | WS_HSCROLL);
			w->r.bottom = w->r.top + l->row + 4;
			if ((w->style & 3) != 3)
				l->edit = create(0, u"Edit", w->text, WS_CHILD | WS_VISIBLE |
				    128, 2, 2, MAX(client(w).right - 24, 1), l->row, h,
				    (HANDLE)1001, NULL, NULL);
		}
		return 0;
	}
	if (!l)
		return default_proc(h, msg, wp, lp);
	combo = l->combo;
	if (l->edit && (msg == 12 || msg == 13 || msg == 14 || msg == 0x102))
		return send_to(l->edit, msg, wp, lp);
	if (l->edit && msg == 5 && window_of(l->edit))
		set_pos(window_of(l->edit), NULL, 2, 2, MAX(1, client(w).right - 24),
		    l->row, 0x14);
	if (l->edit && msg == 0x111 && (HANDLE)lp == l->edit) {
		if ((wp >> 16) == 0x300)
			NOTIFY(w, 5);
		return 0;
	}
	if (combo && msg >= 0x401 && msg <= 0x40e) {
		switch (msg) {
		case 0x401: case 0x40b: {
			int mask = FIELD(int, lp, 0);
			const void *s = FIELD(void *, lp, 16);
			wc *tmp = NULL;

			if (!(mask & 1) || !s || s == INVALID)
				s = u"";
			else if (msg == 0x401)
				s = tmp = dup16(s);
			i = insert_item(l, FIELD(i64, lp, 8), s, 0);
			free(tmp);
			if (i >= 0 && (mask & 32))
				l->items[i].data = FIELD(i64, lp, 48);
			choices_changed(w, l, 0);
			return i;
		}
		case 0x402: {
			HANDLE old = l->images;
			l->images = (HANDLE)lp;
			return (i64)old;
		}
		case 0x403: return (i64)l->images;
		case 0x40c:
			if (FIELD(i64, lp, 8) == -1 && l->edit && (FIELD(int, lp, 0) & 1))
				return send_to(l->edit, 12, 0, FIELD(i64, lp, 16));
			return 0;
		case 0x406: return (i64)h;
		case 0x407: return (i64)l->edit;
		}
	}
	if (l->multiple) {
		switch (msg) {
		case 0x185:
			if ((int)lp < -1 || (int)lp >= l->count)
				return -1;
			for (n = 0; n < l->count; n++)
				if ((int)lp < 0 || (int)lp == n)
					l->items[n].selected = !!wp;
			invalidate(w, NULL, 0, 0);
			return 0;
		case 0x187:
			return i >= 0 && i < l->count ? l->items[i].selected : -1;
		case 0x190: case 0x191:
			result = 0;
			for (n = 0; n < l->count; n++)
				if (l->items[n].selected) {
					if (msg == 0x191) {
						if (result >= i)
							break;
						((int *)lp)[result] = n;
					}
					result++;
				}
			return result;
		}
	}
	if (combo)
		msg = list_message(msg);
	switch (msg) {
	case 0x46:	/* The requested height includes the closed-up list. */
		if (combo && !l->open && !(FIELD(u32, lp, 32) & 1)) {
			int height = FIELD(int, lp, 28);
			if (height > l->row + 4)
				l->height = height;
			FIELD(int, lp, 28) = l->row + 4;
		}
		return default_proc(h, msg, wp, lp);
	case 0x82:
		clear_items(l);
		free(l);
		w->control = NULL;
		return 0;
	case 0x0f: case 0x318: paint_choices(w, (HANDLE)wp); return 0;
	case 0x14: return 1;
	case 0x87: return l->open ? 5 : 1;
	case 0x30:
		w->user_font = wp;
		break;
	case 0x31: return w->user_font;
	case 7: case 8:
		if (combo && msg == 8) {
			if (l->open)
				dropdown(w, 0, 0);
			else
				NOTIFY(w, 10);
			if (window_of(h) != w)
				return 0;
		}
		invalidate(w, NULL, 0, 0);
		if (combo || (w->style & 1))
			NOTIFY(w, (combo ? msg - 4 : msg - 3));
		return 0;
	case 0x180: case 0x181:
		result = insert_item(l, msg == 0x180 ? -1 : i, (wc *)lp,
		    msg == 0x180 && (w->style & (combo ? 0x100 : 2)));
		break;
	case 0x182:
		if (i < 0 || i >= l->count)
			return -1;
		free(l->items[i].text);
		memmove(l->items + i, l->items + i + 1,
		    (l->count - i - 1) * sizeof(*l->items));
		if (i <= l->sel)
			l->sel = i == l->sel ? -1 : l->sel - 1;
		result = --l->count;
		break;
	case 0x184: clear_items(l); break;
	case 0x188: return l->sel;
	case 0x18b: return l->count;
	case 0x18e: return l->top;
	case 0x197:
		if (i < 0 || i >= l->count)
			return -1;
		l->top = i;
		break;
	case 0x189: case 0x18a: case 0x199: case 0x19a:
		if (i < 0 || i >= l->count)
			return -1;
		if (msg == 0x199)
			return l->items[i].data;
		if (msg == 0x19a) {
			l->items[i].data = lp;
			return 0;
		}
		n = len16(l->items[i].text);
		if (msg == 0x189)
			memcpy((void *)lp, l->items[i].text, (n + 1) * 2);
		return n;
	case 0x1a1: return l->row;
	case 0x18f: case 0x1a2: case 0x18c:
		i = find_item(l, i, (wc *)lp, msg == 0x1a2);
		if (msg != 0x18c || i < 0)
			return i;
		/* FALLTHROUGH */
	case 0x186:
		if (i < -1 || i >= l->count)
			return -1;
		result = l->sel = i;
		if (l->edit)
			send_to(l->edit, 12, 0, (i64)(i < 0 ? u"" : l->items[i].text));
		break;
	case 0x14f: dropdown(w, wp != 0, 0); return 1;
	case 0x157: return l->open;
	case 0x115:
		switch ((u16)wp) {
		case 0: l->top--; break;
		case 1: l->top++; break;
		case 2: l->top -= rows(w, l); break;
		case 3: l->top += rows(w, l); break;
		case 4: case 5: l->top = w->track_pos; break;
		default: return 0;
		}
		break;
	case 0x20a:
		l->top -= (short)(wp >> 16) / 40;
		break;
	case 0x201:
		set_focus(w);
		if (window_of(h) != w)
			return 0;
		y = (short)(lp >> 16) - (combo ? l->row + 4 : 0);
		if (y < 0) {
			dropdown(w, !l->open, 0);
			return 0;
		}
		i = l->top + y / l->row;
		if (i >= l->count)
			return 0;
		goto choose;
	case 0x203:
		if (combo || (w->style & 1))
			NOTIFY(w, 2);
		return 0;
	case 0x100:
		switch (wp) {
		case 0x26: i = l->sel - 1; break;
		case 0x28: i = l->sel + 1; break;
		case 0x24: i = 0; break;
		case 0x23: i = l->count - 1; break;
		case 0x21: i = l->sel - rows(w, l); break;
		case 0x22: i = l->sel + rows(w, l); break;
		case 0x73: dropdown(w, !l->open, 1); return 0;
		case 13: case 27: dropdown(w, 0, wp == 13); return 0;
		default: return default_proc(h, msg, wp, lp);
		}
		if (!l->count)
			return 0;
		i = MAX(0, MIN(i, l->count - 1));
choose:
		if (l->multiple)
			l->items[i].selected ^= 1;
		l->sel = i;
		if (l->edit)
			send_to(l->edit, 12, 0, (i64)l->items[i].text);
		choices_changed(w, l, 1);
		if (combo && !l->open)
			NOTIFY(w, 9);
		else if (combo && msg == 0x201)
			dropdown(w, 0, 1);
		if (window_of(h) == w && (combo || (w->style & 1)))
			NOTIFY(w, 1);
		return 0;
	default: return default_proc(h, msg, wp, lp);
	}
	choices_changed(w, l, msg == 0x186 || msg == 0x18c);
	return result;
}

/* ---- all of them ---- */

wndproc
control_proc(wndproc f)
{
	return f == button_proc || f == static_proc || f == edit_proc ||
	    f == choices_proc || f == scroll_proc || f == dialog_proc ||
	    f == default_proc ? f : NULL;
}

/* A status bar has up to 255 parts and an independent simple-mode text. */
struct status {
	int n, height, simple;
	int right[255];
	wc *text[256];
	u32 flags[256];
};

static RECT
part_rect(struct window *w, struct status *s, int part)
{
	RECT r = client(w);

	if (part < 255) {
		r.left = part ? s->right[part - 1] : 0;
		if (s->right[part] >= 0)
			r.right = s->right[part];
	}
	return r;
}

static W i64
status_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	struct status *s = w->control;
	int i = wp & 255, k;
	const wc *text;
	size_t n;

	if (msg == 0x81) {
		s = w->control = calloc(1, sizeof(*s));
		if (!s)
			return 0;
		s->n = 1;
		s->right[0] = -1;
		s->height = 22;
	}
	if (!s)
		return default_proc(h, msg, wp, lp);
	switch (msg) {
	case 0x82:
		for (k = 0; k < 256; k++)
			free(s->text[k]);
		free(s);
		w->control = NULL;
		return default_proc(h, msg, wp, lp);
	case 1: case 5:
		if ((w->style & WS_CHILD) && !(w->style & 4)) {
			RECT r = client(w->parent);
			if (w->r.bottom != r.bottom || w->r.left ||
			    w->r.right != r.right || w->r.top != r.bottom - s->height)
				set_pos(w, NULL, 0, r.bottom - s->height, r.right,
				    s->height, 0x14);
		}
		return 0;
	case 0x401: case 0x40b: {	/* SB_SETTEXTA/W */
		wc *value;

		if (i >= s->n && i != 255)
			return 0;
		if (wp & 0x1000)
			unsupported("SB_SETTEXT: owner drawing");
		if (msg == 0x401)
			value = dup16((const char *)lp);
		else {
			text = lp ? (const wc *)lp : u"";
			n = (len16(text) + 1) * 2;
			if (!(value = malloc(n)))
				return 0;
			memcpy(value, text, n);
		}
		free(s->text[i]);
		s->text[i] = value;
		s->flags[i] = wp & 0xff00;
		invalidate(w, NULL, 0, 0);
		return 1;
	}
	case 0x402: case 0x403: case 0x40c: case 0x40d:
		text = s->text[i] ? s->text[i] : u"";
		n = len16(text);
		if (msg == 0x402 || msg == 0x403) {
			n = to8(text, n + 1, msg == 0x402 ? (char *)lp : NULL,
			    msg == 0x402 && lp ? 3*n + 1 : 0) - 1;
		} else if (msg == 0x40d && lp)
			memcpy((void *)lp, text, (n + 1) * 2);
		return (s->flags[i] << 16) | (n & 0xffff);
	case 0x404:			/* SB_SETPARTS */
		if (!wp || wp > 255 || !lp)
			return 0;
		s->n = wp;
		memcpy(s->right, (void *)lp, wp * sizeof(int));
		invalidate(w, NULL, 0, 0);
		return 1;
	case 0x406:
		if (lp)
			memcpy((void *)lp, s->right, MIN(wp, (u64)s->n) * sizeof(int));
		return s->n;
	case 0x407:
		if (!lp)
			return 0;
		FIELD(int, lp, 0) = FIELD(int, lp, 4) = FIELD(int, lp, 8) = 1;
		return 1;
	case 0x408:
		s->height = MIN(32767, MAX(22, (int)wp));
		return 0;
	case 0x409:
		s->simple = !!wp;
		invalidate(w, NULL, 0, 0);
		return 1;
	case 0x40e: return s->simple;
	case 0x40a:
		if (wp >= (u64)s->n || !lp)
			return 0;
		*(RECT *)lp = part_rect(w, s, wp);
		return 1;
	case 0xf: {
		u8 ps[72];
		struct dc *dc = thing_of(BeginPaint(h, ps), G_DC);
		RECT r = client(w);

		fill(dc, &r, 0xf0f0f0);
		dc->s.opaque = 0;
		for (k = 0; k < (s->simple ? 1 : s->n); k++) {
			i = s->simple ? 255 : k;
			r = part_rect(w, s, i);
			if (k && !(s->flags[i] & 0x100))
				line(dc, r.left, 2, r.left, r.bottom-2, 0xcccccc);
			r.left += 4;
			if (s->text[i])
				draw_text(dc, s->text[i], -1, &r, DT_VCENTER | DT_SINGLELINE);
		}
		EndPaint(h, ps);
		return 0;
	}
	default:
		return default_proc(h, msg, wp, lp);
	}
}

/* msctls_progress32: the range and position are signed 32-bit values. */
struct progress { int low, high, pos, step; };

static W i64
progress_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	struct progress *p = w->control;
	i64 old, pos;

	if (msg == 0x81) {
		p = w->control = malloc(sizeof(*p));
		if (!p)
			return 0;
		*p = (struct progress){ 0, 100, 0, 10 };
	}
	if (!p)
		return default_proc(h, msg, wp, lp);
	old = pos = p->pos;
	switch (msg) {
	case 0x82:
		free(p);
		w->control = NULL;
		return default_proc(h, msg, wp, lp);
	case 0xf: {
		u8 ps[72];
		struct dc *d = thing_of(BeginPaint(h, ps), G_DC);
		RECT r = client(w);
		i64 span = (i64)p->high - p->low;

		fill(d, &r, 0xe0e0e0);
		if (span > 0) {
			if (w->style & 4)
				r.top = r.bottom - (pos - p->low) * r.bottom / span;
			else
				r.right = (pos - p->low) * r.right / span;
			fill(d, &r, ACCENT);
		}
		EndPaint(h, ps);
		return 0;
	}
	case 0x401: case 0x406:	/* PBM_SETRANGE, PBM_SETRANGE32 */
		old = (u16)p->low | (u32)(u16)p->high << 16;
		p->low = msg == 0x401 ? (int)(u16)lp : (int)wp;
		p->high = msg == 0x401 ? (int)(u16)(lp >> 16) : (int)lp;
		break;
	case 0x402: pos = (int)wp; break;
	case 0x403: pos += (int)wp; break;
	case 0x404:
		old = p->step;
		p->step = (int)wp;
		return old;
	case 0x405:
		pos += p->step;
		if (pos > p->high)
			pos = p->low;
		else if (pos < p->low)
			pos = p->high;
		break;
	case 0x407:
		if (lp) {
			FIELD(int, lp, 0) = p->low;
			FIELD(int, lp, 4) = p->high;
		}
		return wp ? p->low : p->high;
	case 0x408: return pos;
	case 0x40d: return p->step;
	default:
		return default_proc(h, msg, wp, lp);
	}
	p->pos = MAX(p->low, MIN(p->high, pos));
	invalidate(w, NULL, 0, 0);
	return old;
}

/* MDICLIENT keeps the active child by handle, never by borrowed pointer
 * across WM_MDIACTIVATE. Children can close in their own callbacks. */
struct mdi {
	HANDLE active;
	u32 next;
};

static W i64
mdi_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h), *child;
	struct mdi *m;
	HANDLE old, next;
	void *cs;

	if (!w)
		return 0;
	m = w->control;
	if (msg == 1) {
		if (!(m = w->control = calloc(1, sizeof(*m))))
			return -1;
		cs = FIELD(void *, lp, 0);
		m->next = cs ? FIELD(u32, cs, 8) : 1;
		return 0;
	}
	if (!m)
		return default_proc(h, msg, wp, lp);
	switch (msg) {
	case 0x82:
		w->control = NULL;
		free(m);
		break;
	case 0x220:		/* WM_MDICREATE */
		if (!lp)
			return 0;
		next = create(0x40, FIELD(wc *, lp, 0), FIELD(wc *, lp, 8),
		    FIELD(u32, lp, 40) | WS_CHILD | WS_VISIBLE | WS_CAPTION,
		    FIELD(int, lp, 24), FIELD(int, lp, 28), FIELD(int, lp, 32),
		    FIELD(int, lp, 36), h, (HANDLE)(u64)m->next++,
		    FIELD(HANDLE, lp, 16), (void *)lp);
		if (next && window_of(h) == w)
			tell(w, 0x222, (u64)next, 0);
		return (i64)next;
	case 0x221: case 0x222: case 0x223: case 0x225:
		child = window_of((HANDLE)wp);
		if (!child || child->parent != w)
			return 0;
		if (msg == 0x221) {
			if (m->active == child->t.h)
				m->active = NULL;
			destroy(child);
			return 1;
		}
		if (msg != 0x222) {
			show_window(child, msg == 0x225 ? 3 : 9);
			return 0;
		}
		old = m->active;
		next = child->t.h;
		if (old == next)
			return 0;
		m->active = next;
		if (window_of(old))
			tell(window_of(old), 0x222, (u64)old, (i64)next);
		if (window_of(h) == w && m->active == next && window_of(next) == child)
			tell(child, 0x222, (u64)old, (i64)next);
		if (window_of(h) == w && m->active == next && window_of(next) == child)
			set_focus(child);
		return 0;
	case 0x229:		/* WM_MDIGETACTIVE */
		child = window_of(m->active);
		if (lp)
			*(BOOL *)lp = child && (child->style & 0x01000000);
		return child ? (i64)m->active : 0;
	case 7:
		if ((child = window_of(m->active)))
			set_focus(child);
		return 0;
	}
	return default_proc(h, msg, wp, lp);
}

void
make_controls(void)
{
	static int made;

	if (made)
		return;
	made = 1;
	begin_paint = known("BeginPaint");
	end_paint = known("EndPaint");
	our_class(u"MDICLIENT", 0x4008, mdi_proc, (HANDLE)13, 0);
	our_class(u"Button", 0x4008, button_proc, NULL, 0);
	our_class(u"Static", 0x4008, static_proc, NULL, 0);
	our_class(u"ListBox", 0x4008, choices_proc, NULL, 0);
	our_class(u"ComboBoxEx32", 0x4008, choices_proc, NULL, 0);
	our_class(u"ComboBox", 0x4008, choices_proc, NULL, 0);
	our_class(u"Edit", 0x4008, edit_proc, NULL, 0);
	our_class(u"#32770", 8, dialog_proc, (HANDLE)16, 32);
	our_class(u"msctls_statusbar32", 0x4000, status_proc, NULL, 0);
	our_class(u"msctls_progress32", 0x4000, progress_proc, NULL, 0);
	our_class(u"SysTreeView32", 0x4008, tree_proc, NULL, 0);
	our_class(u"ScrollBar", 0x4008, scroll_proc, NULL, 0);
	make_menu_class();
	make_toolbar();
	make_listview();
}

/* ---- the message box ---- */

struct box { int answer, escape; HANDLE first; };

static W i64
box_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	struct box *b = (struct box *)w->user;

	switch (msg) {
	case 0x111:
		if (b == NULL)
			return 0;
		if (LOWORD(wp) == 2 && lp == 0) {	/* Esc */
			if (b->escape == 0)
				return 0;
			wp = b->escape;
		}
		b->answer = LOWORD(wp);
		return 0;
	case 0x10:
		if (b != NULL && b->escape)
			b->answer = b->escape;
		return 0;
	case 0x07:
		if (b != NULL && b->first != NULL)
			set_focus(window_of(b->first));
		return 0;
	case 0x138: {
		struct dc *d = thing_of((HANDLE)wp, G_DC);

		d->s.text = 0;
		return (i64)sys_brush(5)->t.h;
	}
	case 0x0f: {
		u8 ps[72];
		struct dc *d = thing_of(begin_paint(h, ps), G_DC);
		RECT r = client(w);
		int kind = w->id;
		static const u32 shade[] = { 0, 0xd13438, 0x0078d7, 0xf7b500,
		    0x0078d7 };
		static const wc sign[] = u" ×?!i";

		fill(d, &r, 0xffffff);
		r.top = r.bottom - 50;
		fill(d, &r, 0xf0f0f0);
		if (kind >= 1 && kind <= 4) {
			d->s.font = stock_font(BIG_FONT);
			disc(d, 24, 24, 32, shade[kind], shade[kind], 0);
			d->s.text = 0xffffff;
			d->s.opaque = 0;
			r = (RECT){ 24, 24, 56, 56 };
			draw_text(d, sign + kind, 1, &r, DT_CENTER |
			    DT_VCENTER | DT_SINGLELINE);
		}
		end_paint(h, ps);
		return 0;
	}
	}
	return default_proc(h, msg, wp, lp);
}

static const struct { u8 n, id[3]; } button_sets[] = {
	{ 1, { 1 } }, { 2, { 1, 2 } }, { 3, { 3, 4, 5 } }, { 3, { 6, 7, 2 } },
	{ 2, { 6, 7 } }, { 2, { 4, 2 } }, { 3, { 2, 10, 11 } },
};
static const wc *const button_names[] = { u"", u"OK", u"Cancel", u"&Abort",
    u"&Retry", u"&Ignore", u"&Yes", u"&No", u"", u"", u"&Try again",
    u"&Continue" };

W int
MessageBoxW(HANDLE owner, const wc *text, const wc *title, u32 type)
{
	static int made;
	struct box b = { 0, 0, NULL };
	struct font *f = stock_font(17);
	struct window *w, *o = window_of(owner);
	int i, n, x, set = type & 0xf, icon = type >> 4 & 0xf, wide_, high;
	int cx, cy, was = 0, indent;
	struct dc *d;
	HANDLE h, c;
	RECT r;
	MSG m;

	if (text == NULL)
		text = u"";
	if (title == NULL)
		title = u"Error";
	if (!connect_display()) {
		char *t = dup8(text), *u = dup8(title);

		fprintf(stderr, "%s: %s\n", u, t);
		free(t);
		free(u);
		return set == 4 || set == 3 ? 7 : set == 2 ? 3 : 1;
	}
	if (set >= (int)NELEM(button_sets))
		set = 0;
	if (icon > 4)
		icon = 0;
	n = button_sets[set].n;
	make_controls();
	lock();
	if (!made)
		our_class(u"MessageBox", 8, box_proc, NULL, 0);
	made = 1;
	d = new_dc();
	d->s.font = f;
	use_font(f);
	r = (RECT){ 0, 0, MAX(300, screen_w / 2), 0 };
	high = draw_text(d, text, -1, &r, DT_WORDBREAK | DT_CALCRECT |
	    DT_EXPANDTABS | DT_NOPREFIX);
	wide_ = r.right;
	free_dc(d);
	unlock(NULL);
	indent = icon ? 68 : 24;
	cx = MAX(indent + wide_ + 32, MAX(n * 98 + 24, 160));
	cy = MAX(high, icon ? 32 : 16) + 48 + 50;
	x = (screen_w - cx) / 2;
	h = create(0, u"MessageBox", title, WS_POPUP | WS_CLIPCHILDREN | 0xc80000,
	    x, (screen_h - cy) / 3, cx, cy, owner, (HANDLE)(u64)icon, NULL,
	    NULL);
	if ((w = window_of(h)) == NULL)
		return 0;
	w->user = (u64)&b;
	c = create(0, u"Static", text, WS_CHILD | WS_VISIBLE | 0x80, indent,
	    24 + (icon && high < 32 ? (32 - high) / 2 : 0), wide_ + 4, high + 2,
	    h, NULL, NULL, NULL);
	send_to(c, 0x30, (u64)f->t.h, 0);
	for (i = 0; i < n; i++) {
		int id = button_sets[set].id[i];
		int first = i == MIN((int)(type >> 8 & 3), n - 1);

		if (id == 2 || n == 1)
			b.escape = id;
		c = create(0, u"Button", button_names[id], WS_CHILD |
		    WS_VISIBLE | WS_TABSTOP | first, cx - (n - i) * 96 - 8,
		    cy - 38, 88, 26, h, (HANDLE)(u64)id, NULL, NULL);
		send_to(c, 0x30, (u64)f->t.h, 0);
		if (first)
			b.first = c;
	}
	if (o != NULL) {
		o = root_of(o);
		was = !(o->style & WS_DISABLED);
		o->style |= WS_DISABLED;
	}
	owner = o != NULL ? o->t.h : NULL;
	show_window(w, 1);
	set_focus(window_of(b.first));
	while (b.answer == 0) {
		if (!wait_message(&m))
			break;			/* WM_QUIT: not ours to eat */
		if (window_of(h) == NULL)
			break;
		if (window_of(m.hwnd) == NULL ||
		    root_of(window_of(m.hwnd)) != w || !dialog_key(w, &m)) {
			translate(&m);
			dispatch(&m);
		}
	}
	if (was && window_of(owner) == o) {
		o->style &= ~WS_DISABLED;
		activate(o);
	}
	if (window_of(h) == w)
		destroy(w);
	return b.answer;
}
static W int
MessageBoxA(HANDLE owner, const char *text, const char *title, u32 type)
{
	wc *t = text != NULL ? dup16(text) : NULL;
	wc *u = title != NULL ? dup16(title) : NULL;
	int r = MessageBoxW(owner, t, u, type);

	free(t);
	free(u);
	return r;
}
static W int MessageBoxExW(HANDLE o, const wc *t, const wc *c, u32 how, u16 l)
{ return MessageBoxW(o, t, c, how); }
static W int
MessageBoxIndirectW(const u8 *p)
{
	return MessageBoxW(FIELD(HANDLE, p, 8), FIELD(wc *, p, 24),
	    FIELD(wc *, p, 32), FIELD(u32, p, 40));
}

const struct export control_exports[] = {
	F(MessageBoxA), F(MessageBoxW), F(MessageBoxExW),
	F(MessageBoxIndirectW),
	END
};
