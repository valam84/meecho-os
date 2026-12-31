/* Toolbar button storage and hit testing. TBBUTTON is 32 bytes on x64. */
#include "gui.h"
#include <stdlib.h>
#include <string.h>
void make_toolbar(void);

struct button {
	int image, id;
	u8 state, style, pad[6];
	u64 data;
	i64 label;
};
struct toolbar {
	struct button *buttons;
	int n, cx, cy, ix, iy, pressed, standard;
	HANDLE images[3], target;
};

static int
find_button(struct toolbar *b, int id)
{
	int i;

	for (i = 0; i < b->n; i++)
		if (b->buttons[i].id == id)
			return i;
	return -1;
}

static RECT
bounds(struct toolbar *b, int index)
{
	int i, x = 0, width = 0;

	for (i = 0; i <= index; i++) {
		struct button *a = b->buttons + i;
		x += width;
		width = a->state & 8 ? 0 : a->style & 1 ? 8 : b->cx;
	}
	return (RECT){ x, 0, x + width, b->cy };
}

static void
size_bar(struct window *w, struct toolbar *b)
{
	if (w->parent && !(w->style & 4))
		set_pos(w, NULL, 0, 0, client(w->parent).right, b->cy, 0x14);
}

static W i64
bar_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	static const u8 states[] = { 4, 1, 2, 8, 16, 128 };
	struct window *w = window_of(h);
	struct toolbar *b = w->control;
	struct button *a;
	int i, n, at, result = 1;
	RECT r;

	if (msg == 1) {
		b = w->control = calloc(1, sizeof(*b));
		if (!b)
			return -1;
		b->target = w->parent ? w->parent->t.h : NULL;
		b->cx = b->cy = 24;
		b->ix = b->iy = 16;
		b->pressed = -1;
		size_bar(w, b);
		return 0;
	}
	if (!b)
		return default_proc(h, msg, wp, lp);
	switch (msg) {
	case 0x82:
		free(b->buttons);
		free(b);
		w->control = NULL;
		return default_proc(h, msg, wp, lp);
	case 0xf: {
		u8 ps[72];
		HANDLE dc = BeginPaint(h, ps);
		struct dc *d = thing_of(dc, G_DC);
		RECT area = client(w);

		fill(d, &area, 0xf0f0f0);
		for (i = 0; i < b->n; i++) {
			a = b->buttons + i;
			r = bounds(b, i);
			if (r.left == r.right)
				continue;
			if (a->style & 1) {
				r.left += 4;
				r.right = r.left + 1;
				fill(d, &r, 0xb0b0b0);
				continue;
			}
			if ((a->state & 3) || i == b->pressed)
				fill(d, &r, 0xcce8ff);
			if (a->image >= 0 && b->standard && !b->images[0]) {
				static const wc *const glyphs[] = {
				    u"▦", u"☷", u"≡", u"▤", u"▲", u"↗", u"★", u"⌂",
				    u"←", u"→", u"+", u"−", u"?", u"✕", u"↻" };
				d->s.font = stock_font(17);
				d->s.opaque = 0;
				d->s.text = (a->state & 4) ? 0x303030 : 0x888888;
				draw_text(d, glyphs[a->image % NELEM(glyphs)], -1, &r,
				    DT_SINGLELINE | DT_CENTER | DT_VCENTER);
			} else if (a->image >= 0)
				ImageList_Draw(!(a->state & 4) && b->images[2] ?
				    b->images[2] : b->images[0], a->image, dc,
				    r.left + (b->cx - b->ix) / 2,
				    (b->cy - b->iy) / 2, 1);
		}
		EndPaint(h, ps);
		return 0;
	}
	case 0x201: case 0x202:
		at = -1;
		for (i = 0; i < b->n; i++) {
			r = bounds(b, i);
			if ((short)lp >= r.left && (short)lp < r.right &&
			    (short)(lp >> 16) >= 0 && (short)(lp >> 16) < r.bottom &&
			    !(b->buttons[i].style & 1) && (b->buttons[i].state & 4))
				at = i;
		}
		if (msg == 0x201) {
			b->pressed = at;
			if (at >= 0)
				capture(w);
		} else {
			i = b->pressed;
			b->pressed = -1;
			capture(NULL);
			if (i >= 0 && i == at) {
				invalidate(w, NULL, 0, 0);
				return send_to(b->target, 0x111, b->buttons[i].id, (i64)h);
			}
		}
		break;
	case 0x414: case 0x444: case 0x415: case 0x443:
		n = msg == 0x414 || msg == 0x444 ? (int)wp : 1;
		at = msg == 0x414 || msg == 0x444 ? b->n : (int)wp;
		if (!lp || n <= 0 || n > 65535 - b->n || at < 0 || at > b->n)
			return 0;
		a = realloc(b->buttons, (b->n + n) * sizeof(*a));
		if (!a)
			return 0;
		b->buttons = a;
		memmove(a + at + n, a + at, (b->n - at) * sizeof(*a));
		memcpy(a + at, (void *)lp, n * sizeof(*a));
		b->n += n;
		break;
	case 0x416:
		if (wp >= (u64)b->n)
			return 0;
		a = b->buttons + wp;
		b->n--;
		memmove(a, a + 1, (b->n - wp) * sizeof(*a));
		break;
	case 0x417:
		if (wp >= (u64)b->n || !lp)
			return 0;
		*(struct button *)lp = b->buttons[wp];
		return 1;
	case 0x418: return b->n;
	case 0x419: return find_button(b, wp);
	case 0x432:
		if ((HANDLE)lp != INVALID)
			return -1;
		b->standard = 1;
		result = 0;
		break;
	case 0x41d: case 0x433:
		i = msg == 0x41d ? (int)wp : find_button(b, wp);
		if (i < 0 || i >= b->n || !lp)
			return 0;
		*(RECT *)lp = bounds(b, i);
		return 1;
	case 0x41e: return wp == sizeof(struct button);
	case 0x41f:
		b->cx = MAX(1, (u16)lp);
		b->cy = MAX(1, (u16)(lp >> 16));
		break;
	case 0x420:
		b->ix = (u16)lp;
		b->iy = (u16)(lp >> 16);
		b->cx = b->ix + 8;
		b->cy = b->iy + 8;
		break;
	case 0x421: size_bar(w, b); return 0;
	case 0x425: {
		HANDLE old = b->target;
		b->target = (HANDLE)wp;
		return (i64)old;
	}
	case 0x430: case 0x434: case 0x436:
		i = msg == 0x430 ? 0 : msg == 0x434 ? 1 : 2;
		{
			HANDLE old = b->images[i];
			b->images[i] = (HANDLE)lp;
			invalidate(w, NULL, 0, 0);
			return (i64)old;
		}
	case 0x431: return (i64)b->images[0];
	case 0x435: return (i64)b->images[1];
	case 0x437: return (i64)b->images[2];
	case 0x453:
		if (!lp)
			return 0;
		FIELD(int, lp, 0) = b->n ? bounds(b, b->n - 1).right : 0;
		FIELD(int, lp, 4) = b->cy;
		return 1;
	case 0x43a: return b->cx | ((u32)b->cy << 16);
	default:
		if (msg < 0x401 || msg > 0x412)
			return default_proc(h, msg, wp, lp);
		i = find_button(b, wp);
		if (i < 0)
			return msg == 0x412 ? -1 : 0;
		a = b->buttons + i;
		if (msg == 0x412)
			return a->state;
		if (msg == 0x411)
			a->state = lp;
		else if (msg >= 0x409 && msg <= 0x40e)
			return !!(a->state & states[msg - 0x409]);
		else if (msg <= 0x406) {
			n = states[msg - 0x401];
			a->state = (a->state & ~n) | (lp ? n : 0);
		} else
			return 0;
	}
	invalidate(w, NULL, 0, 0);
	return result;
}

struct band {
	HANDLE child;
	u32 id, style;
	int width, min, height;
	RECT rect;
};
struct rebar {
	struct band *v;
	int n, arranging;
};

static void
arrange(struct window *w, struct rebar *bar)
{
	int space = client(w).right, x = 0, i, right, height = 24;
	struct window *child;

	if (bar->arranging)
		return;
	bar->arranging = 1;
	if (w->parent && !(w->style & 4))
		space = client(w->parent).right;
	for (i = 0; i < bar->n; i++)
		if (bar->v[i].height > 0 && bar->v[i].height <= screen_h)
			height = MAX(height, bar->v[i].height);
	if (!(w->style & 4))
		set_pos(w, NULL, 0, 0, space, height, 0x14);
	for (i = 0; i < bar->n; i++) {
		struct band *b = bar->v + i;

		right = i + 1 == bar->n ? space : MIN(space, x + MIN(space, MAX(0, MAX(b->width, b->min))));
		b->rect = (RECT){ x, 0, right, height };
		child = window_of(b->child);
		if (child && child != w && child->parent)
			set_pos(child, NULL, x, 0, right - x, height, 0x14);
		x = right;
	}
	bar->arranging = 0;
}

static W i64
rebar_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	struct rebar *bar = w->control;
	struct band *b;
	int i = wp;
	u32 mask;

	if (msg == 1) {
		bar = w->control = calloc(1, sizeof(*bar));
		if (!bar)
			return -1;
		arrange(w, bar);
		return 0;
	}
	if (!bar)
		return default_proc(h, msg, wp, lp);
	switch (msg) {
	case 0x82:
		free(bar->v);
		free(bar);
		w->control = NULL;
		return default_proc(h, msg, wp, lp);
	case 5: arrange(w, bar); return 0;
	case 0x111: case 0x4e: return tell(w->parent, msg, wp, lp);
	case 0x40c: return bar->n;
	case 0x41b: return client(w).bottom;
	case 0x409:
		if (i < 0 || i >= bar->n)
			return 0;
		*(RECT *)lp = bar->v[i].rect;
		return 1;
	case 0x402:
		if (i < 0 || i >= bar->n)
			return 0;
		bar->n--;
		memmove(bar->v + i, bar->v + i + 1, (bar->n - i) * sizeof(*b));
		break;
	case 0x401: case 0x40a: case 0x406: case 0x40b: case 0x41c: case 0x41d:
		if (!lp || FIELD(u32, lp, 0) < 76)
			return 0;
		if (msg == 0x401 || msg == 0x40a) {
			if (i == -1)
				i = bar->n;
			if (i > bar->n || i < 0)
				return 0;
			b = realloc(bar->v, (bar->n + 1) * sizeof(*b));
			if (!b)
				return 0;
			bar->v = b;
			memmove(b + i + 1, b + i, (bar->n - i) * sizeof(*b));
			bar->n++;
			b[i] = (struct band){ 0 };
		}
		if (i < 0 || i >= bar->n)
			return 0;
		b = bar->v + i;
		mask = FIELD(u32, lp, 4);
#define BAND(bit, type, offset, field) do { \
	if (mask & bit) { \
		if (msg >= 0x41c) FIELD(type, lp, offset) = b->field; \
		else b->field = FIELD(type, lp, offset); \
	} \
} while (0)
		BAND(1, u32, 8, style);
		BAND(16, HANDLE, 40, child);
		BAND(32, int, 48, min);
		BAND(32, int, 52, height);
		BAND(64, int, 56, width);
		BAND(256, u32, 72, id);
#undef BAND
		TRACE("band %d %x child %p width %d height %d", i, mask, b->child, b->width, b->height);
		if (msg >= 0x41c)
			return 1;
		break;
	default: return default_proc(h, msg, wp, lp);
	}
	arrange(w, bar);
	return 1;
}

void
make_toolbar(void)
{
	our_class(u"ReBarWindow32", 0x4008, rebar_proc, (HANDLE)16, 0);
	our_class(u"ToolbarWindow32", 0x4008, bar_proc, NULL, 0);
}

static W HANDLE
CreateStatusWindowW(u32 style, const wc *text, HANDLE parent, int id)
{
	HANDLE h;

	make_controls();
	h = create(0, u"msctls_statusbar32", text, style, 0, 0, 0, 0,
	    parent, (HANDLE)(u64)id, NULL, NULL);
	if (h && text)
		send_to(h, 0x40b, 0, (i64)text);
	return h;
}

static W HANDLE
CreateToolbarEx(HANDLE parent, u32 style, u32 id, int count, HANDLE app,
    u64 resource, struct button *buttons, int n, int w, int h, int ix,
    int iy, u32 size)
{
	HANDLE bar;

	TRACE("CreateToolbarEx %d icons %p %llx, %d buttons, size %u",
	    count, app, (unsigned long long)resource, n, size);
	if (size != sizeof(*buttons) || ((count > 0 || resource) && app != INVALID))
		return fail(ERROR_NOT_SUPPORTED), NULL;
	make_controls();
	bar = create(0, u"ToolbarWindow32", u"", style, 0, 0, 0, 0, parent,
	    (HANDLE)(u64)id, NULL, NULL);
	if (!bar)
		return NULL;
	if (app == INVALID)
		send_to(bar, 0x432, resource, (i64)app);
	if (ix && iy)
		send_to(bar, 0x420, 0, ix | (u32)iy << 16);
	if (w && h)
		send_to(bar, 0x41f, 0, w | (u32)h << 16);
	if (n && !send_to(bar, 0x444, n, (i64)buttons)) {
		destroy(window_of(bar));
		return NULL;
	}
	send_to(bar, 0x421, 0, 0);
	return bar;
}

static W u32
DllGetVersion(u32 *v)
{
	if (!v || (v[0] != 20 && v[0] != 32))
		return 0x80070057;
	v[1] = 5;
	v[2] = 82;
	v[3] = 0;
	v[4] = 2;
	if (v[0] == 32) {
		v[5] = 0;
		FIELD(u64, v, 24) = (5ULL << 48) | (82ULL << 32);
	}
	return 0;
}

const struct export toolbar_exports[] = {
	F(CreateToolbarEx), F(CreateStatusWindowW), F(DllGetVersion), END
};
