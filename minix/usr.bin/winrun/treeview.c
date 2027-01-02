/* Tree items have stable addresses. The array is kept in preorder so that
 * a subtree is one contiguous range, including its collapsed descendants. */
#include "gui.h"
#include <stdlib.h>
#include <string.h>

struct item {
	u32 mask;
	HANDLE handle;
	u32 state, change;
	wc *text;
	int room, image, selected_image, children;
	i64 data;
};
struct node {
	struct item item;
	struct node *parent;
	int depth;
};
struct tree {
	struct node **v, *sel;
	int count, indent, row, top, wide;
	HANDLE font, images;
};
struct header { HANDLE from; u64 id; int code; };
struct change {
	struct header hdr;
	u32 action;
	struct item before, after;
	POINT pt;
};
struct custom {
	struct header hdr;
	u32 stage;
	HANDLE dc;
	RECT rect;
	u64 item;
	u32 state;
	i64 data;
	u32 text, back;
	int level;
};

static int
index_of(struct tree *t, const void *item)
{
	int i;

	for (i = 0; i < t->count; i++)
		if (t->v[i] == item)
			return i;
	return -1;
}

static int
past(struct tree *t, int i)
{
	int d = t->v[i++]->depth;

	while (i < t->count && t->v[i]->depth > d)
		i++;
	return i;
}

static int
step(struct tree *t, int i)
{
	return t->v[i]->item.state & 32 ? i + 1 : past(t, i);
}

static int
row_of(struct tree *t, struct node *n)
{
	int i, row = 0;

	for (i = 0; i < t->count; i = step(t, i), row++)
		if (t->v[i] == n)
			return row;
	return -1;
}

static struct node *
at_row(struct tree *t, int row)
{
	int i;

	for (i = 0; i < t->count; i = step(t, i))
		if (row-- == 0)
			return t->v[i];
	return NULL;
}

static void
assign(struct node *n, const struct item *a, int wide)
{
	struct item *b = &n->item;

	if (a->mask & 1) {
		wc *s = a->text;

		if (!s || s == INVALID)
			s = calloc(1, 2);
		else if (!wide)
			s = dup16((char *)s);
		else {
			size_t size = (len16(s) + 1) * 2;
			s = malloc(size);
			if (s)
				memcpy(s, a->text, size);
		}
		if (!s)
			die("out of memory");
		free(b->text);
		b->text = s;
	}
	if (a->mask & 2)
		b->image = a->image;
	if (a->mask & 4)
		b->data = a->data;
	if (a->mask & 8)
		b->state = (b->state & ~a->change) | (a->state & a->change);
	if (a->mask & 32)
		b->selected_image = a->selected_image;
	if (a->mask & 64)
		b->children = a->children;
	b->mask |= a->mask;
	b->handle = n;
}

static i64
insert_node(struct tree *t, void *arg, int wide)
{
	HANDLE parent = FIELD(HANDLE, arg, 0), after = FIELD(HANDLE, arg, 8);
	int p = index_of(t, parent), a = index_of(t, after), at;
	struct node *n;

	if (p < 0 && parent && (u32)(u64)parent != 0xffff0000)
		return 0;
	n = calloc(1, sizeof(*n));
	if (!n)
		return 0;
	if (p >= 0) {
		n->parent = t->v[p];
		n->depth = n->parent->depth + 1;
	}
	assign(n, (struct item *)((u8 *)arg + 16), wide);
	at = p < 0 ? t->count : past(t, p);
	if ((u32)(u64)after == 0xffff0001)
		at = p + 1;
	else if (a >= 0 && t->v[a]->parent == n->parent)
		at = past(t, a);
	else if ((u32)(u64)after == 0xffff0003 && n->item.text)
		for (at = p + 1; at < t->count && t->v[at]->parent == n->parent;
		    at = past(t, at))
			if (t->v[at]->item.text && cmpi16(n->item.text, t->v[at]->item.text) < 0)
				break;
	t->v = realloc(t->v, (t->count + 1UL) * sizeof(*t->v));
	if (!t->v)
		die("out of memory");
	memmove(t->v + at + 1, t->v + at, (t->count - at) * sizeof(*t->v));
	t->v[at] = n;
	t->count++;
	return (i64)n;
}

static void
reveal(struct window *w, struct tree *t, struct node *n)
{
	struct node *p;
	int row, rows = MAX(1, client(w).bottom / t->row);

	for (p = n->parent; p; p = p->parent)
		p->item.state |= 32;
	row = row_of(t, n);
	t->top = MAX(0, MIN(row, MAX(t->top, row - rows + 1)));
	invalidate(w, NULL, 0, 0);
}

static int
select_node(struct window *w, struct tree *t, struct node *n, u32 action)
{
	HANDLE h = w->t.h;
	struct change c = { .hdr = { h, w->id, t->wide ? -450 : -401 },
	    .action = action };

	if (n == t->sel)
		return 1;
	if (t->sel)
		c.before = t->sel->item;
	if (n)
		c.after = n->item;
	if (tell(w->parent, 0x4e, w->id, (i64)&c) || window_of(h) != w ||
	    (n && index_of(t, n) < 0))
		return 0;
	if (t->sel)
		t->sel->item.state &= ~2;
	t->sel = n;
	if (n) {
		n->item.state |= 2;
		reveal(w, t, n);
		c.after = n->item;
	}
	c.hdr.code--;
	invalidate(w, NULL, 0, 0);
	tell(w->parent, 0x4e, w->id, (i64)&c);
	return 1;
}

static void
paint_tree(struct window *w, struct tree *t)
{
	u8 ps[72];
	HANDLE h = w->t.h, dc = BeginPaint(h, ps);
	struct dc *d = thing_of(dc, G_DC);
	RECT area = client(w);
	struct custom c = { .hdr = { h, w->id, -12 }, .stage = 1,
	    .dc = dc, .rect = area };
	int row = -t->top, i, flags;

	fill(d, &area, 0xffffff);
	d->s.opaque = 0;
	flags = tell(w->parent, 0x4e, w->id, (i64)&c);
	if (window_of(h) != w)
		return;
	if (!(flags & 4))
		for (i = 0; i < t->count && row * t->row < area.bottom; i = step(t, i), row++) {
			struct node *n = t->v[i];
			RECT r = { 0, row * t->row, area.right, (row + 1) * t->row };
			int result = 0, selected = n == t->sel;

			if (row < 0)
				continue;
			d->s.font = thing_of(t->font, G_FONT);
			if (!d->s.font)
				d->s.font = stock_font(17);
			c.stage = 0x10001;
			c.rect = r;
			c.item = (u64)n;
			c.data = n->item.data;
			c.state = selected;
			c.level = n->depth;
			c.text = selected ? 0xffffff : 0;
			c.back = selected ? 0xd77800 : 0xffffff;
			if (flags & 32) {
				result = tell(w->parent, 0x4e, w->id, (i64)&c);
				if (window_of(h) != w)
					return;
				if (i >= t->count || t->v[i] != n)
					break;
			}
			if (result & 4)
				continue;
			fill(d, &r, (c.back & 255) << 16 | (c.back & 0xff00) | (c.back >> 16 & 255));
			d->s.text = c.text;
			r.left = 3 + n->depth * t->indent;
			if (i + 1 < t->count && t->v[i+1]->parent == n)
				draw_text(d, n->item.state & 32 ? u"−" : u"+", 1, &r, 36);
			r.left += t->indent;
			if (n->item.text)
				draw_text(d, n->item.text, -1, &r, DT_VCENTER | DT_NOPREFIX | DT_SINGLELINE);
		}
	if (flags & 16) {
		c.stage = 2;
		c.rect = area;
		tell(w->parent, 0x4e, w->id, (i64)&c);
	}
	if (window_of(h) == w)
		EndPaint(h, ps);
}

W i64
tree_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	struct tree *t = w->control;
	struct node *n = (struct node *)lp;
	struct item *item = (struct item *)lp;
	i64 result = 1;
	int i, end, at;

	if (msg == 1) {
		t = w->control = calloc(1, sizeof(*t));
		if (!t)
			return -1;
		t->row = 18;
		t->indent = 15;
		t->wide = tell(w->parent, 0x55, (u64)h, 3) == 2;
		return 0;
	}
	if (!t)
		return default_proc(h, msg, wp, lp);
	switch (msg) {
	case 0xf: paint_tree(w, t); return 0;
	case 0x14: return 1;
	case 0x30: t->font = (HANDLE)wp; break;
	case 0x31: return (i64)t->font;
	case 0x87: return 0x81;
	case 0x2005: result = t->wide; t->wide = !!wp; break;
	case 0x2006: return t->wide;
	case 0x1100: case 0x1132:
		result = insert_node(t, (void *)lp, msg == 0x1132);
		break;
	case 0x1101: case 0x82:
		at = 0;
		end = t->count;
		if (msg != 0x82 && lp && (u32)lp != 0xffff0000) {
			if ((at = index_of(t, n)) < 0)
				return 0;
			end = past(t, at);
		}
		for (i = at; i < end; i++) {
			if (t->v[i] == t->sel)
				t->sel = NULL;
			free(t->v[i]->item.text);
			free(t->v[i]);
		}
		if (msg == 0x82) {
			free(t->v);
			free(t);
			w->control = NULL;
			return default_proc(h, msg, wp, lp);
		}
		if (end < t->count)
			memmove(t->v + at, t->v + end, (t->count - end) * sizeof(*t->v));
		t->count -= end - at;
		t->top = 0;
		break;
	case 0x1102:
		if (index_of(t, n) < 0)
			return 0;
		if ((wp & 3) == 3)
			n->item.state ^= 32;
		else if (wp & 2)
			n->item.state |= 32;
		else
			n->item.state &= ~32;
		break;
	case 0x1105: return t->count;
	case 0x1106: return t->indent;
	case 0x1107: t->indent = MAX(10, MIN((int)wp, 256)); break;
	case 0x1108: return (i64)t->images;
	case 0x1109: result = (i64)t->images; t->images = (HANDLE)lp; break;
	case 0x110a:
		if (wp == 0 || (wp == 4 && !n))
			return t->count ? (i64)t->v[0] : 0;
		if (wp == 9)
			return (i64)t->sel;
		if (wp == 5)
			return (i64)at_row(t, t->top);
		if ((i = index_of(t, n)) < 0)
			return 0;
		switch (wp) {
		case 1:
			i = past(t, i);
			return i < t->count && t->v[i]->parent == n->parent ? (i64)t->v[i] : 0;
		case 2:
			while (--i >= 0 && t->v[i]->depth > n->depth)
				continue;
			return i >= 0 && t->v[i]->parent == n->parent ? (i64)t->v[i] : 0;
		case 3: return (i64)n->parent;
		case 4: return i + 1 < t->count && t->v[i+1]->parent == n ? (i64)t->v[i+1] : 0;
		case 6: case 7: return (i64)at_row(t, row_of(t, n) + (wp == 6 ? 1 : -1));
		default: return 0;
		}
	case 0x110b:
		if (wp != 9 || (n && index_of(t, n) < 0))
			return 0;
		return select_node(w, t, n, 0);
	case 0x110c: case 0x113e: case 0x110d: case 0x113f:
		if (!item || (i = index_of(t, item->handle)) < 0)
			return 0;
		n = t->v[i];
		if (msg & 1) {
			assign(n, item, msg == 0x113f);
			break;
		}
		if ((item->mask & 1) && item->text && item->room > 0) {
			const wc *s = n->item.text ? n->item.text : u"";
			size_t len = len16(s), cap = item->room - 1;

			if (msg == 0x113e) {
				memcpy(item->text, s, 2 * MIN(len, cap));
				item->text[MIN(len, cap)] = 0;
			} else {
				len = to8(s, len, (char *)item->text, cap);
				((char *)item->text)[MIN(len, cap)] = 0;
			}
		}
		item->state = n->item.state & item->change;
		item->data = n->item.data;
		item->image = n->item.image;
		item->selected_image = n->item.selected_image;
		item->children = past(t, i) > i + 1 || n->item.children;
		return 1;
	case 0x1110: return client(w).bottom / t->row;
	case 0x1114:
		if (index_of(t, n) < 0)
			return 0;
		reveal(w, t, n);
		return 1;
	case 0x111b: result = t->row; t->row = MAX(1, MIN(512, (int)wp)); break;
	case 0x111c: return t->row;
	case 0x201: case 0x203:
		set_focus(w);
		n = at_row(t, t->top + (short)(lp >> 16) / t->row);
		if (!n)
			return 0;
		if (msg == 0x203 || (short)lp < (n->depth + 1) * t->indent)
			n->item.state ^= 32;
		else
			return select_node(w, t, n, 1);
		break;
	case 0x100:
		n = t->sel;
		if (!n || wp == 36)
			n = at_row(t, 0);
		else if (wp == 38 || wp == 40)
			n = at_row(t, row_of(t, n) + (wp == 40 ? 1 : -1));
		else if (wp == 37 && !(n->item.state & 32))
			n = n->parent;
		else if (wp == 39 && (n->item.state & 32))
			n = (struct node *)tree_proc(h, 0x110a, 4, (i64)n);
		else if (wp == 37 || wp == 39)
			return tree_proc(h, 0x1102, wp == 39 ? 2 : 1, (i64)n);
		else
			return 0;
		return n ? select_node(w, t, n, 2) : 0;
	default: return default_proc(h, msg, wp, lp);
	}
	invalidate(w, NULL, 0, 0);
	return result;
}
