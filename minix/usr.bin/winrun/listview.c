/* Report view. A missing string means the owner supplies the text through
 * LVN_GETDISPINFO. Keep the item's lParam even for callback text. */
#include "gui.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

struct hdr { HANDLE from; u64 id; int code; };
struct lvitem {
	u32 mask;
	int row, col;
	u32 state, change;
	wc *text;
	int room, image;
	i64 data;
	int indent, group;
	u32 cols;
	void *columns, *formats;
	int index;
};
struct row { wc **cells; int n, image; u32 state; i64 data; };
struct col { wc *title; int width; };
struct view {
	struct row *rows;
	int n, capacity, top, wide, virtual, focus;
	struct col *cols;
	int count;
	u32 style;
	HANDLE font, header, images[3];
};

static wc *
label(const void *s, int wide)
{
	size_t n;
	wc *p;

	if (!s || s == INVALID)
		return NULL;
	if (!wide)
		return dup16(s);
	n = (len16(s) + 1) * 2;
	if (!(p = malloc(n)))
		die("out of memory");
	memcpy(p, s, n);
	return p;
}

static int
copy_label(const wc *text, void *out, int room, int wide)
{
	size_t n, limit;

	if (!out || room <= 0)
		return 0;
	if (!text)
		text = u"";
	n = len16(text);
	limit = room - 1;
	if (wide) {
		memcpy(out, text, MIN(limit, n) * 2);
		((wc *)out)[MIN(limit, n)] = 0;
	} else {
		n = to8(text, n, out, limit);
		((char *)out)[MIN(limit, n)] = 0;
	}
	return MIN(n, limit);
}

static void
free_row(struct row *r)
{
	int i;

	for (i = 0; i < r->n; i++)
		free(r->cells[i]);
	free(r->cells);
}

static int
resize_rows(struct view *v, int n)
{
	int i;

	if (n < 0 || n > 1000000)
		return 0;
	if (n > v->capacity) {
		int cap = MAX(n, 2 * v->capacity + 16);
		struct row *p = realloc(v->rows, cap * sizeof(*p));

		if (!p)
			return 0;
		v->rows = p;
		v->capacity = cap;
	}
	for (i = n; i < v->n; i++)
		free_row(v->rows + i);
	if (n > v->n)
		memset(v->rows + v->n, 0, (n - v->n) * sizeof(*v->rows));
	v->n = n;
	if (v->focus >= n)
		v->focus = -1;
	v->top = MIN(v->top, MAX(n - 1, 0));
	return 1;
}

static int
cell(struct row *r, struct lvitem *a, int wide, u32 mask)
{
	int col = a->col;

	if (col < 0 || col >= 1024)
		return 0;
	if (mask & 1) {
		wc *s = label(a->text, wide);

		if (col >= r->n) {
			r->cells = realloc(r->cells, (col + 1) * sizeof(wc *));
			if (!r->cells)
				die("out of memory");
			while (r->n <= col)
				r->cells[r->n++] = NULL;
		}
		free(r->cells[col]);
		r->cells[col] = s;
	}
	if (mask & 2)
		r->image = a->image;
	if (mask & 4)
		r->data = a->data;
	if (mask & 8)
		r->state = (r->state & ~a->change) | (a->state & a->change);
	return 1;
}

static wc *
cell_text(struct window *w, struct view *v, int i, int j)
{
	struct row *r = v->rows + i;
	struct { struct hdr hdr; struct lvitem a; } n = {
	    .hdr = { w->t.h, w->id, v->wide ? -177 : -150 },
	    .a = { .mask = 1, .row = i, .col = j, .data = r->data, .room = 1024 } };
	wc buf[1024] = { 0 };
	int wide = v->wide;

	if (j < r->n && r->cells[j])
		return label(r->cells[j], 1);
	if (!v->virtual && (j >= r->n || !r->n) && (!r->n || r->cells[0]))
		return NULL;
	n.a.text = buf;
	tell(w->parent, 0x4e, w->id, (i64)&n);
	buf[1023] = 0;
	return label(n.a.text, wide);
}

static int
column(struct view *v, int at, const u8 *a, int wide, int header)
{
	struct col *p;
	u32 mask = FIELD(u32, a, 0);

	if (at < 0 || v->count >= 1024)
		return -1;
	at = MIN(at, v->count);
	p = realloc(v->cols, (v->count + 1) * sizeof(*p));
	if (!p)
		return -1;
	v->cols = p;
	memmove(p + at + 1, p + at, (v->count - at) * sizeof(*p));
	p[at].title = mask & (header ? 2 : 4) ?
	    label(FIELD(void *, a, header ? 8 : 16), wide) : NULL;
	p[at].width = mask & (header ? 1 : 2) ? FIELD(int, a, header ? 4 : 8) : 100;
	v->count++;
	return at;
}

static void
paint(struct window *w, struct view *v, int header)
{
	HANDLE h = w->t.h;
	u8 ps[72];
	struct dc *d = thing_of(BeginPaint(h, ps), G_DC);
	int y, x, i, j;
	RECT area = client(w);

	fill(d, &area, header ? 0xeeeeee : 0xffffff);
	d->s.opaque = 0;
	d->s.font = thing_of(v->font, G_FONT);
	if (!d->s.font)
		d->s.font = stock_font(17);
	y = !header && v->header ? 22 : 0;
	for (i = header ? 0 : v->top; i < (header ? 1 : v->n) && y < area.bottom; i++) {
		RECT r = { 0, y, area.right, y + 20 };
		int selected = !header && (v->rows[i].state & 2);

		if (selected)
			fill(d, &r, 0x0078d7);
		d->s.text = selected ? 0xffffff : 0;
		x = 0;
		for (j = 0; j < MAX(v->count, 1) && x < area.right; j++) {
			int width = v->count ? MAX(0, MIN(32767, v->cols[j].width)) : area.right;
			wc *s;

			r.left = x + 4;
			r.right = x + width - 2;
			if (header) {
				s = v->count ? label(v->cols[j].title, 1) : NULL;
			} else {
				if (!j && v->images[1] && v->rows[i].image >= 0) {
					ImageList_Draw(v->images[1], v->rows[i].image, d->t.h,
					    r.left, y + 2, 1);
					r.left += 19;
				}
				s = cell_text(w, v, i, j);
				if (window_of(h) != w) {
					free(s);
					return;
				}
				if (i >= v->n) {
					free(s);
					goto done;
				}
			}
			if (s && r.right > r.left)
				draw_text(d, s, -1, &r, DT_VCENTER | DT_SINGLELINE |
				    DT_NOPREFIX | DT_END_ELLIPSIS);
			free(s);
			x += width;
		}
		y += 20;
	}
done:
	EndPaint(h, ps);
}

static void
free_view(struct view *v)
{
	int i;

	resize_rows(v, 0);
	free(v->rows);
	for (i = 0; i < v->count; i++)
		free(v->cols[i].title);
	free(v->cols);
	free(v);
}

static W i64
header_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	struct view *v = w->control;
	int i;

	if (msg == 1) {
		v = w->control = calloc(1, sizeof(*v));
		return v ? 0 : -1;
	}
	if (msg == 0x82 && v) {
		free_view(v);
		w->control = NULL;
	}
	if (w->parent && w->parent->control && !cmpi16(w->parent->class->name, u"SysListView32"))
		v = w->parent->control;
	else
		v = w->control;
	if (!v)
		return default_proc(h, msg, wp, lp);
	switch (msg) {
	case 0xf: paint(w, v, 1); return 0;
	case 0x1200: return v->count;
	case 0x1201: case 0x120a:
		i = column(v, wp, (u8 *)lp, msg == 0x120a, 1);
		invalidate(w, NULL, 0, 0);
		return i;
	case 0x1203: case 0x120b:
		if (wp >= (u64)v->count)
			return 0;
		if (FIELD(u32, lp, 0) & 1)
			FIELD(int, lp, 4) = v->cols[wp].width;
		if (FIELD(u32, lp, 0) & 2)
			copy_label(v->cols[wp].title, FIELD(void *, lp, 8),
			    FIELD(int, lp, 24), msg == 0x120b);
		return 1;
	}
	return default_proc(h, msg, wp, lp);
}

static i64
notify_row(struct window *w, int code, int i, u32 old, u32 state, i64 data)
{
	struct {
		struct hdr hdr;
		int row, col;
		u32 state, old, mask;
		POINT pt;
		i64 data;
	} n = { { w->t.h, w->id, code }, i, 0, state, old, 8, {0, 0}, data };

	return tell(w->parent, 0x4e, w->id, (i64)&n);
}

static W i64
list_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	struct view *v = w->control;
	struct lvitem *a = (struct lvitem *)lp;
	struct row *r;
	int i = wp, j, count, pages;
	i64 result = 1;
	u32 mask, old;
	wc *s;

	if (msg == 1) {
		v = w->control = calloc(1, sizeof(*v));
		if (!v)
			return -1;
		v->focus = -1;
		v->virtual = !!(w->style & 0x1000);
		v->wide = tell(w->parent, 0x55, (u64)h, 3) == 2;
		if ((w->style & 3) == 1 && !(w->style & 0x4000))
			v->header = create(0, u"SysHeader32", u"", WS_CHILD | WS_VISIBLE,
			    0, 0, client(w).right, 22, h, NULL, NULL, NULL);
		return 0;
	}
	if (!v)
		return default_proc(h, msg, wp, lp);
	pages = MAX(1, (client(w).bottom - (v->header ? 22 : 0)) / 20);
	switch (msg) {
	case 0x82:
		free_view(v);
		w->control = NULL;
		return default_proc(h, msg, wp, lp);
	case 0xf: paint(w, v, 0); return 0;
	case 0x14: return 1;
	case 5:
		if (v->header)
			set_pos(window_of(v->header), NULL, 0, 0, client(w).right, 22, 0x14);
		break;
	case 0x30: v->font = (HANDLE)wp; break;
	case 0x31: return (i64)v->font;
	case 0x87: return 0x81;
	case 0x2005: result = v->wide; v->wide = !!wp; break;
	case 0x2006: return v->wide;
	case 0x1002: case 0x1003:
		if (wp >= 3)
			return 0;
		result = (i64)v->images[wp];
		if (msg == 0x1003)
			v->images[wp] = (HANDLE)lp;
		break;
	case 0x1004: return v->n;
	case 0x1007: case 0x104d:
		if (!a || a->row < 0 || a->col || v->virtual)
			return -1;
		i = MIN(a->row, v->n);
		if (!resize_rows(v, v->n + 1))
			return -1;
		r = v->rows + i;
		memmove(r + 1, r, (v->n - 1 - i) * sizeof(*r));
		*r = (struct row){ .image = -1 };
		cell(r, a, msg == 0x104d, a->mask);
		result = i;
		break;
	case 0x1008:
		if (i < 0 || i >= v->n)
			return 0;
		free_row(v->rows + i);
		v->n--;
		memmove(v->rows + i, v->rows + i + 1, (v->n - i) * sizeof(*v->rows));
		if (v->focus >= i)
			v->focus--;
		break;
	case 0x1009: resize_rows(v, 0); break;
	case 0x100c:
		for (j = MAX(i, -1) + 1; j < v->n; j++)
			if ((v->rows[j].state & (lp & 15)) == (lp & 15))
				return j;
		return -1;
	case 0x1013:
		if (i < 0 || i >= v->n)
			return 0;
		v->top = MIN(i, MAX(v->top, i - pages + 1));
		break;
	case 0x1019: case 0x105f:
		if (i < 0 || i >= v->count)
			return 0;
		mask = FIELD(u32, lp, 0);
		if (mask & 2)
			FIELD(int, lp, 8) = v->cols[i].width;
		if (mask & 4)
			copy_label(v->cols[i].title, FIELD(void *, lp, 16),
			    FIELD(int, lp, 24), msg == 0x105f);
		if (mask & 8)
			FIELD(int, lp, 28) = i;
		if (mask & 32)
			FIELD(int, lp, 36) = i;
		return 1;
	case 0x103b:
		if (i != v->count || !lp)
			return 0;
		for (j = 0; j < i; j++)
			((int *)lp)[j] = j;
		return 1;
	case 0x101b: case 0x1061:
		result = column(v, i, (u8 *)lp, msg == 0x1061, 0);
		if (v->header)
			invalidate(window_of(v->header), NULL, 0, 0);
		break;
	case 0x101c:
		if (i < 0 || i >= v->count)
			return 0;
		free(v->cols[i].title);
		v->count--;
		memmove(v->cols + i, v->cols + i + 1, (v->count - i) * sizeof(*v->cols));
		break;
	case 0x101d: case 0x101e:
		if (i < 0 || i >= v->count)
			return 0;
		if (msg == 0x101d)
			return v->cols[i].width;
		v->cols[i].width = (short)lp < 0 ? 120 : (short)lp;
		break;
	case 0x101f: return (i64)v->header;
	case 0x1027: return v->top;
	case 0x1028: return pages;
	case 0x102b:
		if (i < -1 || i >= v->n)
			return 0;
		for (j = i < 0 ? 0 : i; j < (i < 0 ? v->n : i + 1); j++) {
			r = v->rows + j;
			old = r->state;
			r->state = (old & ~a->change) | (a->state & a->change);
			if (r->state & 1)
				v->focus = j;
			if (old != r->state)
				notify_row(w, -101, j, old, r->state, r->data);
			if (window_of(h) != w)
				return 0;
		}
		break;
	case 0x102c: return i >= 0 && i < v->n ? v->rows[i].state & lp : 0;
	case 0x102f:
		if (!v->virtual || !resize_rows(v, i))
			return 0;
		break;
	case 0x1032:
		count = 0;
		for (i = 0; i < v->n; i++)
			count += !!(v->rows[i].state & 2);
		return count;
	case 0x1036:
		result = v->style;
		mask = wp ? wp : ~0u;
		v->style = (v->style & ~mask) | (lp & mask);
		break;
	case 0x1037: return v->style;
	case 0x1006: case 0x104c: case 0x102e: case 0x1074:
		if (msg == 0x1006 || msg == 0x104c)
			i = a->row;
		if (i < 0 || i >= v->n)
			return 0;
		result = cell(v->rows + i, a, msg == 0x104c || msg == 0x1074,
		    msg == 0x1006 || msg == 0x104c ? a->mask : 1);
		break;
	case 0x1005: case 0x104b: case 0x102d: case 0x1073:
		mask = 1;
		if (msg == 0x1005 || msg == 0x104b) {
			i = a->row;
			mask = a->mask;
		}
		if (i < 0 || i >= v->n || a->col < 0)
			return 0;
		r = v->rows + i;
		if (mask & 4)
			a->data = r->data;
		if (mask & 8)
			a->state = r->state & a->change;
		if (mask & 2)
			a->image = r->image;
		if (mask & 1) {
			s = cell_text(w, v, i, a->col);
			result = copy_label(s, a->text, a->room, msg == 0x104b || msg == 0x1073);
			free(s);
		}
		return msg == 0x1005 || msg == 0x104b ? 1 : result;
	case 0x20a:
		v->top = MAX(0, MIN(v->n - pages, v->top + ((short)(wp >> 16) < 0 ? 3 : -3)));
		break;
	case 0x201: case 0x203: case 0x100:
		if (msg == 0x100) {
			if (wp == 13 && v->focus >= 0 && v->focus < v->n)
				return notify_row(w, -4, v->focus, 0, 0, v->rows[v->focus].data);
			i = wp == 36 ? 0 : wp == 35 ? v->n - 1 :
			    v->focus + (wp == 38 ? -1 : wp == 40 ? 1 : 0);
		} else {
			set_focus(w);
			i = v->top + ((short)(lp >> 16) - (v->header ? 22 : 0)) / 20;
		}
		if (i < 0 || i >= v->n)
			return 0;
		for (j = 0; j < v->n; j++)
			v->rows[j].state &= ~3u;
		v->focus = i;
		v->rows[i].state |= 3;
		v->top = MIN(i, MAX(v->top, i - pages + 1));
		invalidate(w, NULL, 0, 0);
		notify_row(w, -101, i, 0, 3, v->rows[i].data);
		if (msg == 0x203 && window_of(h) == w && i < v->n)
			return notify_row(w, -3, i, 0, 0, v->rows[i].data);
		return 0;
	default: return default_proc(h, msg, wp, lp);
	}
	invalidate(w, NULL, 0, 0);
	return result;
}

struct tab_item {
	wc *text;
	int image;
	u32 state;
	i64 param;
};
struct tabs {
	struct tab_item *items;
	int count, current;
	HANDLE images;
};

static W i64
tab_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	struct tabs *t = w->control;
	struct hdr hdr = { h, w->id, -552 };
	int i = wp, result = 1;
	wc *s;

	if (msg == 1) {
		t = w->control = calloc(1, sizeof(*t));
		if (!t)
			return -1;
		t->current = -1;
		return 0;
	}
	if (!t)
		return default_proc(h, msg, wp, lp);
	switch (msg) {
	case 0x82: case 0x1309:
		while (t->count)
			free(t->items[--t->count].text);
		free(t->items);
		t->items = NULL;
		t->current = -1;
		if (msg == 0x82) {
			free(t);
			w->control = NULL;
			return default_proc(h, msg, wp, lp);
		}
		break;
	case 0x1302: return (i64)t->images;
	case 0x1303: {
		HANDLE old = t->images;
		t->images = (HANDLE)lp;
		return (i64)old;
	}
	case 0x1304: return t->count;
	case 0x1307: case 0x133e:
		if (i < 0 || !lp)
			return -1;
		i = MIN(i, t->count);
		t->items = realloc(t->items, (t->count + 1UL) * sizeof(*t->items));
		if (!t->items)
			die("out of memory");
		memmove(t->items + i + 1, t->items + i, (t->count - i) * sizeof(*t->items));
		t->items[i] = (struct tab_item){ .image = -1 };
		if (!t->count++)
			t->current = 0;
		else if (t->current >= i)
			t->current++;
		result = i;
		goto update;
	case 0x1308:
		if (i < 0 || i >= t->count)
			return 0;
		free(t->items[i].text);
		t->count--;
		memmove(t->items + i, t->items + i + 1, (t->count - i) * sizeof(*t->items));
		if (t->current >= i)
			t->current = t->count ? MAX(0, t->current - 1) : -1;
		break;
	case 0x1305: case 0x133c: case 0x1306: case 0x133d:
		if (i < 0 || i >= t->count || !lp)
			return 0;
		if (msg == 0x1305 || msg == 0x133c) {
			if (FIELD(u32, lp, 0) & 1)
				copy_label(t->items[i].text, FIELD(void *, lp, 16),
				    FIELD(int, lp, 24), msg == 0x133c);
			if (FIELD(u32, lp, 0) & 2)
				FIELD(int, lp, 28) = t->items[i].image;
			if (FIELD(u32, lp, 0) & 8)
				FIELD(i64, lp, 32) = t->items[i].param;
			if (FIELD(u32, lp, 0) & 16)
				FIELD(u32, lp, 4) = t->items[i].state & FIELD(u32, lp, 8);
			return 1;
		}
	update:
		if (FIELD(u32, lp, 0) & 1) {
			s = label(FIELD(void *, lp, 16), msg == 0x133d || msg == 0x133e);
			free(t->items[i].text);
			t->items[i].text = s;
		}
		if (FIELD(u32, lp, 0) & 2)
			t->items[i].image = FIELD(int, lp, 28);
		if (FIELD(u32, lp, 0) & 8)
			t->items[i].param = FIELD(i64, lp, 32);
		if (FIELD(u32, lp, 0) & 16) {
			u32 mask = FIELD(u32, lp, 8);
			t->items[i].state = (t->items[i].state & ~mask) |
			    (FIELD(u32, lp, 4) & mask);
		}
		break;
	case 0x130a:
		if (i < 0 || i >= t->count)
			return 0;
		*(RECT *)lp = (RECT){ i * 110, 0, (i + 1) * 110, 25 };
		return 1;
	case 0x130b: return t->current;
	case 0x130c:
		if (i < -1 || i >= t->count)
			return -1;
		result = t->current;
		t->current = i;
		break;
	case 0x1328:
		((RECT *)lp)->top += wp ? -25 : 25;
		return 0;
	case 0x201:
		i = (short)lp / 110;
		if (i < 0 || i >= t->count || (short)(lp >> 16) >= 25 || i == t->current)
			return 0;
		if (tell(w->parent, 0x4e, w->id, (i64)&hdr) || window_of(h) != w || i >= t->count)
			return 0;
		t->current = i;
		invalidate(w, NULL, 0, 0);
		hdr.code = -551;
		return tell(w->parent, 0x4e, w->id, (i64)&hdr);
	case 0xf: {
		u8 ps[72];
		struct dc *d = thing_of(BeginPaint(h, ps), G_DC);
		RECT area = client(w);

		fill(d, &area, 0xeeeeee);
		d->s.font = stock_font(17);
		d->s.opaque = 0;
		for (i = 0; i < t->count; i++) {
			RECT r = { i * 110, 0, i * 110 + 109, 25 };
			fill(d, &r, i == t->current ? 0xffffff : 0xdddddd);
			if (t->items[i].text)
				draw_text(d, t->items[i].text, -1, &r, DT_CENTER |
				    DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
		}
		EndPaint(h, ps);
		return 0;
	}
	default: return default_proc(h, msg, wp, lp);
	}
	invalidate(w, NULL, 0, 0);
	return result;
}

struct spin { int low, high, pos; HANDLE buddy; };

static W i64
spin_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	struct spin *s = w->control;
	int old, pos;

	if (msg == 1) {
		s = w->control = calloc(1, sizeof(*s));
		if (!s)
			return -1;
		s->low = 100;
		return 0;
	}
	if (!s)
		return default_proc(h, msg, wp, lp);
	old = s->pos;
	switch (msg) {
	case 0x82: free(s); w->control = NULL; break;
	case 0x465: s->high = (short)lp; s->low = (short)(lp >> 16); return 0;
	case 0x466: return (u16)s->high | ((u32)s->low << 16);
	case 0x469: {
		HANDLE prev = s->buddy;
		s->buddy = (HANDLE)wp;
		return (i64)prev;
	}
	case 0x46a: return (i64)s->buddy;
	case 0x46f: s->low = wp; s->high = lp; return 0;
	case 0x470:
		if (wp)
			*(int *)wp = s->low;
		if (lp)
			*(int *)lp = s->high;
		return 0;
	case 0x468: return (u16)s->pos;
	case 0x472:
		if (lp)
			*(BOOL *)lp = 0;
		return s->pos;
	case 0x201: case 0x467: case 0x471:
		if (msg == 0x201) {
			struct { struct hdr hdr; int pos, delta; } n = {
			    { h, w->id, -722 }, s->pos,
			    (short)(lp >> 16) < client(w).bottom / 2 ? 1 : -1 };

			if (s->low > s->high)
				n.delta = -n.delta;
			if (tell(w->parent, 0x4e, w->id, (i64)&n) || window_of(h) != w)
				return 0;
			pos = (u32)old + n.delta;
		} else
			pos = msg == 0x467 ? (short)lp : (int)lp;
		s->pos = MAX(MIN(s->low, s->high), MIN(MAX(s->low, s->high), pos));
		if (s->buddy && (w->style & 2)) {
			char number[32];
			wc digits[32];
			snprintf(number, sizeof(number), "%d", s->pos);
			to16(number, strlen(number) + 1, digits, 32);
			send_to(s->buddy, 12, 0, (i64)digits);
		}
		return old;
	case 0xf: {
		u8 ps[72];
		struct dc *d = thing_of(BeginPaint(h, ps), G_DC);
		RECT r = client(w);

		fill(d, &r, 0xeeeeee);
		d->s.font = stock_font(17);
		d->s.opaque = 0;
		r.bottom /= 2;
		draw_text(d, u"▲", 1, &r, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
		r.top = r.bottom;
		r.bottom *= 2;
		draw_text(d, u"▼", 1, &r, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
		EndPaint(h, ps);
		return 0;
	}
	}
	return default_proc(h, msg, wp, lp);
}

/* Explicitly tracked tips. Text is copied when the control receives
 * TOOLINFO. The owner can move and hide the tip with TTM_TRACK*. */
struct tip {
	struct tip *next;
	HANDLE owner;
	u64 id;
	wc *s;
};
struct tips { struct tip *head; int x, y, n; };

static W i64
tip_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	struct tips *t = w->control;
	struct tip *a, **p;
	const void *text;

	if (msg == 1) {
		t = w->control = calloc(1, sizeof(*t));
		return t ? 0 : -1;
	}
	if (!t)
		return default_proc(h, msg, wp, lp);
	switch (msg) {
	case 0x82:
		while ((a = t->head)) {
			t->head = a->next;
			free(a->s);
			free(a);
		}
		free(t);
		w->control = NULL;
		break;
	case 0x40d: return t->n;
	case 0x412:
		t->x = (short)lp;
		t->y = (short)(lp >> 16);
		return 0;
	case 0x41c: show_window(w, 0); return 0;
	case 0x404: case 0x432: case 0x405: case 0x433: case 0x411:
		if (!lp || FIELD(u32, lp, 0) < 56)
			return 0;
		for (p = &t->head; (a = *p); p = &a->next)
			if (a->owner == FIELD(HANDLE, lp, 8) && a->id == FIELD(u64, lp, 16))
				break;
		if (msg == 0x411) {
			if (!wp)
				show_window(w, 0);
			else if (a && a->s) {
				send_to(h, 12, 0, (i64)a->s);
				set_pos(w, NULL, t->x, t->y, 16 + 9 * len16(a->s), 26, 0x50);
			}
			return 0;
		}
		if (msg == 0x405 || msg == 0x433) {
			if (a) {
				*p = a->next;
				free(a->s);
				free(a);
				t->n--;
			}
			return 0;
		}
		text = FIELD(void *, lp, 48);
		if (a || (u64)text < 65536 || text == INVALID)
			return 0;
		a = calloc(1, sizeof(*a));
		if (!a)
			return 0;
		a->owner = FIELD(HANDLE, lp, 8);
		a->id = FIELD(u64, lp, 16);
		a->s = label(text, msg == 0x432);
		*p = a;
		t->n++;
		return 1;
	case 0xf: {
		u8 ps[72];
		struct dc *d = thing_of(BeginPaint(h, ps), G_DC);
		RECT r = client(w);
		fill(d, &r, 0xffffda);
		d->s.opaque = 0;
		d->s.font = stock_font(17);
		if (w->text)
			draw_text(d, w->text, -1, &r, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
		EndPaint(h, ps);
		return 0;
	}
	}
	return default_proc(h, msg, wp, lp);
}

void make_listview(void);
void
make_listview(void)
{
	our_class(u"tooltips_class32", 8, tip_proc, NULL, 0);
	our_class(u"SysTabControl32", 0x4008, tab_proc, NULL, 0);
	our_class(u"msctls_updown32", 0x4008, spin_proc, NULL, 0);
	our_class(u"SysListView32", 0x4008, list_proc, NULL, 0);
	our_class(u"SysHeader32", 0x4008, header_proc, NULL, 0);
}
