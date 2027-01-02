/* Standard RT_MENU templates, program-created menus and menu bars. */
#include "gui.h"
#include <stdlib.h>
#include <string.h>

#define POPUP 0x10
#define BYPOS 0x400
#define SEP 0x800
#define DISABLED 3
#define CHECKED 8
#define RADIO 0x200

struct entry {
	u32 flags, id;
	HANDLE sub;
	wc *text;
	HANDLE checked, unchecked, image;
	u64 data;
};
struct menu {
	struct thing t;
	struct entry *items;
	int n;
	HANDLE parent, background;
	u32 style, height, help;
	u64 data;
};

static W HANDLE
CreateMenu(void)
{
	struct menu *m = calloc(1, sizeof(*m));
	LOCKED;

	if (!m)
		die("out of memory");
	return name_thing(m, G_MENU);
}

W BOOL
DestroyMenu(HANDLE h)
{
	struct menu *m;
	int i;
	LOCKED;

	if (!(m = thing_of(h, G_MENU)))
		return 0;
	forget_thing(m);
	for (i = 0; i < m->n; i++) {
		free(m->items[i].text);
		if (m->items[i].sub)
			DestroyMenu(m->items[i].sub);
	}
	free(m->items);
	free(m);
	return 1;
}

static W BOOL
AppendMenuW(HANDLE h, u32 flags, u64 id, const wc *s)
{
	struct menu *m, *sub = NULL, *p;
	struct entry *v;
	wc *copy;
	int depth = 0;
	size_t size;
	LOCKED;

	if (!(m = thing_of(h, G_MENU)))
		return 0;

	if (flags & POPUP) {
		if (!(sub = thing_of((HANDLE)id, G_MENU)) || sub->parent)
			return 0;
		for (p = m; p; p = thing_of(p->parent, G_MENU))
			if (p == sub || ++depth > 64)
				return 0;
		sub->parent = h;
	} else if (!s && !(flags & (4 | 0x100)))
		flags |= SEP;
	const wc *value = s;
	if (!s || (flags & (4 | 0x100)))
		s = u"";
	size = (len16(s) + 1) * 2;
	v = realloc(m->items, (m->n + 1UL) * sizeof(*v));
	if (!v || !(copy = malloc(size)))
		die("out of memory");
	memcpy(copy, s, size);
	m->items = v;
	v[m->n++] = (struct entry){ .flags = flags, .id = id,
	    .sub = sub ? sub->t.h : NULL, .text = copy,
	    .data = flags & 0x100 ? (u64)value : 0,
	    .image = flags & 4 ? (HANDLE)(u64)value : NULL };
	return 1;
}

static W BOOL
AppendMenuA(HANDLE h, u32 flags, u64 id, const char *s)
{
	wc *p = s && !(flags & (4 | 0x100)) ? dup16(s) : NULL;
	BOOL ok = AppendMenuW(h, flags, id, flags & (4 | 0x100) ? (const wc *)s : p);
	free(p);
	return ok;
}

/* A popup's children immediately follow its label. The last entry in
 * each level (including a popup) carries the end bit. */
static HANDLE
read_level(struct reader *r, int depth, int extended)
{
	HANDLE h, sub;
	u32 flags, id;
	const wc *s;

	if (depth > 64)
		return NULL;
	h = CreateMenu();
	do {
		if (extended) {
			u16 info;

			take(r, -(uintptr_t)r->p & 3);
			flags = read_dword(r);
			flags |= read_dword(r);
			id = read_dword(r);
			info = read_word(r);
			flags |= (info & 1 ? POPUP : 0) | (info & 0x80);
		} else {
			flags = read_word(r);
			id = flags & POPUP ? 0 : read_word(r);
		}
		s = field_name(r);
		if (r->bad || (s && (u64)s < 0x10000))
			goto bad;
		if (extended && (flags & POPUP)) {
			take(r, -(uintptr_t)r->p & 3);
			read_dword(r);	/* help ID */
		}
		sub = flags & POPUP ? read_level(r, depth + 1, extended) : NULL;
		if ((flags & POPUP) && !sub)
			goto bad;
		if (!AppendMenuW(h, flags & ~0x80, sub ? (u64)sub : id, s)) {
			if (sub)
				DestroyMenu(sub);
			goto bad;
		}
	} while (!(flags & 0x80));
	return h;
bad:
	DestroyMenu(h);
	return NULL;
}

W HANDLE
LoadMenuW(HANDLE app, const wc *name)
{
	u32 size;
	const u8 *p = find_resource(app, (wc *)4, name, &size);
	struct reader r;
	u16 version;

	if (!p || size < 4)
		return fail(1814), NULL;
	r = (struct reader){ p, p + size, 0 };
	version = read_word(&r);
	if (version > 1)
		return fail(1814), NULL;
	take(&r, read_word(&r));
	return read_level(&r, 0, version);
}

static W HANDLE
LoadMenuA(HANDLE app, const char *name)
{
	wc *s = resource_wide(name);
	HANDLE h = LoadMenuW(app, s);
	resource_drop(s);
	return h;
}

/* MF_BYCOMMAND searches below the current level as well. */
static struct menu *
lookup(HANDLE h, u32 id, u32 flags, int *at)
{
	struct menu *m = thing_of(h, G_MENU), *sub;
	int i;

	if (!m)
		return NULL;
	if (flags & BYPOS) {
		if (id >= (u32)m->n)
			return NULL;
		*at = id;
		return m;
	}
	for (i = 0; i < m->n; i++) {
		if (m->items[i].sub) {
			sub = lookup(m->items[i].sub, id, flags, at);
			if (sub)
				return sub;
		} else if (m->items[i].id == id) {
			*at = i;
			return m;
		}
	}
	return NULL;
}

static struct entry *
item(HANDLE h, u32 id, u32 flags)
{
	int at;
	struct menu *m = lookup(h, id, flags, &at);
	return m ? m->items + at : NULL;
}

static W BOOL
DeleteMenu(HANDLE h, u32 id, u32 flags)
{
	int i;
	struct menu *m;
	LOCKED;

	if (!(m = lookup(h, id, flags, &i)))
		return 0;
	if (m->items[i].sub)
		DestroyMenu(m->items[i].sub);
	free(m->items[i].text);
	m->n--;
	memmove(m->items + i, m->items + i + 1, (m->n - i) * sizeof(*m->items));
	return 1;
}

static W int
GetMenuItemCount(HANDLE h)
{
	LOCKED;
	struct menu *m = thing_of(h, G_MENU);
	return m ? m->n : -1;
}

static W u32
GetMenuItemID(HANDLE h, int n)
{
	LOCKED;
	struct entry *e = item(h, n, BYPOS);
	return e && !e->sub ? e->id : (u32)-1;
}

static W HANDLE
GetSubMenu(HANDLE h, int n)
{
	LOCKED;
	struct entry *e = item(h, n, BYPOS);
	return e ? e->sub : NULL;
}

static W int
GetMenuStringW(HANDLE h, u32 id, wc *out, int n, u32 flags)
{
	LOCKED;
	struct entry *e = item(h, id, flags);
	int len = e ? len16(e->text) : 0;

	if (out && n > 0) {
		len = MIN(n - 1, len);
		if (e)
			memcpy(out, e->text, len * 2);
		out[len] = 0;
	}
	return len;
}

static W int
GetMenuStringA(HANDLE h, u32 id, char *out, int n, u32 flags)
{
	LOCKED;
	struct entry *e = item(h, id, flags);
	int len = e ? to8(e->text, len16(e->text), out, out && n > 0 ? n-1 : 0) : 0;

	if (out && n > 0) {
		len = MIN(len, n - 1);
		out[len] = 0;
	}
	return len;
}

static W u32
GetMenuState(HANDLE h, u32 id, u32 flags)
{
	LOCKED;
	struct entry *e = item(h, id, flags);
	if (!e)
		return (u32)-1;
	return e->sub ? (e->flags & 255) | (u32)GetMenuItemCount(e->sub) << 8 :
	    e->flags;
}

static u32
change(HANDLE h, u32 id, u32 flags, u32 mask)
{
	LOCKED;
	struct entry *e = item(h, id, flags);
	u32 old;

	if (!e)
		return (u32)-1;
	old = e->flags & mask;
	e->flags = (e->flags & ~mask) | (flags & mask);
	return old;
}

static W BOOL
CheckMenuRadioItem(HANDLE h, u32 first, u32 last, u32 check, u32 flags)
{
	struct menu *m;
	int at, i;
	LOCKED;

	if (check < first || check > last ||
	    !(m = lookup(h, check, flags, &at)) || (m->items[at].flags & SEP))
		return 0;
	/* Command numbers can be sparse. Only siblings form a group. */
	for (i = 0; i < m->n; i++) {
		struct entry *e = &m->items[i];
		u32 id = flags & BYPOS ? (u32)i : e->id;

		if (id >= first && id <= last && !(e->flags & SEP)) {
			e->flags &= ~(RADIO | CHECKED);
			if (i == at)
				e->flags |= RADIO | CHECKED;
		}
	}
	return 1;
}

static W u32 CheckMenuItem(HANDLE h, u32 id, u32 flags)
{ return change(h, id, flags, CHECKED); }
static W int EnableMenuItem(HANDLE h, u32 id, u32 flags)
{ return change(h, id, flags, DISABLED); }

static W HANDLE
GetMenu(HANDLE h)
{
	struct window *w = window_of(h);
	return w && w->menu_height ? (HANDLE)w->id : NULL;
}

static W BOOL
DrawMenuBar(HANDLE h)
{
	struct window *w = window_of(h);
	if (!w || (w->style & WS_CHILD))
		return 0;
	w->nc = 1;
	invalidate(w, NULL, 1, 1);
	return 1;
}

static W BOOL
SetMenu(HANDLE h, HANDLE menu)
{
	struct window *w = window_of(h);
	RECT r;

	if (!w || (w->style & WS_CHILD) || (menu && !thing_of(menu, G_MENU)))
		return 0;
	w->id = (u64)menu;
	w->menu_height = menu ? MENU_HEIGHT : 0;
	layout++;
	DrawMenuBar(h);
	r = client(w);
	tell(w, 5, 0, (u16)r.right | (u32)(u16)r.bottom << 16);
	return 1;
}

static int
width(struct entry *e)
{
	struct font *f = stock_font(17);
	use_font(f);
	if (e->flags & 0x100)
		return 96;
	if (e->image)
		return MENU_HEIGHT;
	return 18 + text_width(f, e->text, len16(e->text));
}

/* DRAWITEMSTRUCT for ODT_MENU. The caller holds the GUI lock only
 * for the nonclient bar. Check the objects again after a callback. */
static int
draw_entry(struct window *w, struct menu *m, struct entry *e, struct dc *d,
    RECT r, int bar)
{
	if (e->flags & 0x100) {
		HANDLE h = w->t.h, menu = m->t.h;
		struct {
			u32 type, ctl, id, action, state;
			HANDLE menu, dc;
			RECT area;
			u64 data;
		} draw = { 1, 0, e->id, 1, (e->flags & DISABLED ? 4 : 0) |
		    (e->flags & CHECKED ? 8 : 0), menu, d->t.h, r, e->data };
		if (bar)
			unlock(NULL);
		tell(w, 0x2b, 0, (i64)&draw);
		if (bar)
			lock();
		return window_of(h) == w && thing_of(menu, G_MENU) == m;
	}
	if (e->image) {
		struct bitmap *b = thing_of(e->image, G_BITMAP);
		if (b)
			copy_bitmap(d, r.left, r.top, b);
	}
	if (*e->text)
		draw_text(d, e->text, -1, &r, DT_SINGLELINE | DT_VCENTER |
		    (bar ? DT_CENTER : 0));
	return 1;
}

void
draw_menu(struct window *w, struct dc *d)
{
	struct menu *m = thing_of((HANDLE)w->id, G_MENU);
	RECT r = { 0, 0, w->r.right - w->r.left, MENU_HEIGHT };
	int i;

	fill(d, &r, 0xf0f0f0);
	d->s.opaque = 0;
	d->s.font = stock_font(17);
	for (i = 0; m && i < m->n; i++) {
		struct entry *e = m->items + i;
		d->s.text = e->flags & DISABLED ? 0x888888 : 0;
		r.right = r.left + width(e);
		if (!draw_entry(w, m, e, d, r, 1))
			break;
		r.left = r.right;
	}
}

struct tracking { HANDLE h; u32 flags, command; };
static struct window *popup_at(struct window *, HANDLE, int, int, struct tracking *);

static W i64
popup_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h), *parent = w->parent;
	struct menu *m = thing_of((HANDLE)w->user, G_MENU);
	int x = (short)lp, y = (short)(lp >> 16), i;
	RECT r = client(w);
	struct dc *dc;
	u8 ps[72];

	switch (msg) {
	case 0xf:
		dc = thing_of(BeginPaint(h, ps), G_DC);
		if (m && m->background && brush_of(m->background))
			fill_brush(dc, &r, brush_of(m->background));
		else
			fill(dc, &r, 0xffffff);
		dc->s.opaque = 0;
		for (i = 0; m && i < m->n; i++) {
			struct entry *e = m->items + i;
			r.top = i * MENU_HEIGHT;
			r.bottom = r.top + MENU_HEIGHT;
			if (e->flags & SEP) {
				line(dc, 4, r.top + 12, r.right-4, r.top + 12, 0xcccccc);
				continue;
			}
			dc->s.text = e->flags & DISABLED ? 0x888888 : 0;
			if ((e->flags & (CHECKED | RADIO)) == (CHECKED | RADIO)) {
				RECT dot = { 8, r.top + 9, 13, r.top + 14 };
				fill(dc, &dot, 0x333333);
			} else if (e->flags & CHECKED) {
				line(dc, 5, r.top + 11, 9, r.top + 15, 0x333333);
				line(dc, 9, r.top + 15, 16, r.top + 8, 0x333333);
			}
			r.left = 22;
			if (!draw_entry(parent, m, e, dc, r, 0) || window_of(h) != w)
				break;
		}
		EndPaint(h, ps);
		return 0;
	case 0x201: case 0x215: {
		HANDLE sub = NULL, owner = parent->t.h;
		int command = -1, left = w->r.left, top = w->r.top;
		struct tracking *t = w->control;

		if (msg == 0x201 && m && x >= 0 && x < r.right && y >= 0 &&
		    y / MENU_HEIGHT < m->n) {
			struct entry *e = m->items + y / MENU_HEIGHT;
			if (e->flags & (DISABLED | SEP))
				return 0;
			command = e->id;
			sub = e->sub;
		}
		destroy(w);
		if (window_of(owner) == parent) {
			if (sub)
				popup_at(parent, sub, left, top, t);
			else if (t && command >= 0)
				t->command = command;
			else if (command >= 0)
				post(parent, 0x111, (u16)command, 0);
		}
		return 0;
	}
	}
	return default_proc(h, msg, wp, lp);
}

void
make_menu_class(void)
{
	our_class(u"MenuPopup", 0, popup_proc, NULL, 0);
}

static struct window *
popup_at(struct window *w, HANDLE sub, int x, int y, struct tracking *t)
{
	struct menu *m = thing_of(sub, G_MENU);
	struct window *popup;
	int i, cx = 100;
	HANDLE h;

	if (!m || !m->n)
		return NULL;
	for (i = 0; i < m->n; i++)
		cx = MAX(cx, width(m->items + i) + 32);
	h = create(4, u"MenuPopup", NULL, WS_CHILD | WS_BORDER | WS_CLIPSIBLINGS,
	    MAX(0, MIN(x, client(w).right - cx)), MAX(0, MIN(y, client(w).bottom - m->n * MENU_HEIGHT)), cx, m->n * MENU_HEIGHT + 2,
	    w->t.h, NULL, w->module, NULL);
	if (!(popup = window_of(h)))
		return NULL;
	popup->user = (u64)sub;
	popup->overlay = 1;
	popup->control = t;
	if (t)
		t->h = h;
	set_pos(popup, NULL, 0, 0, 0, 0, 0x53);
	if (window_of(h) == popup)
		capture(popup);
	return window_of(h);
}

void
menu_click(struct window *w, int x)
{
	struct menu *m = thing_of((HANDLE)w->id, G_MENU);
	int i, left = 0;

	for (i = 0; m && i < m->n; i++) {
		struct entry *e = m->items + i;
		int right = left + width(e);

		if (x >= left && x < right && !(e->flags & (DISABLED | SEP))) {
			if (e->sub)
				popup_at(w, e->sub, left, 0, NULL);
			else
				post(w, 0x111, (u16)e->id, 0);
			return;
		}
		left = right;
	}
}

/* MENUITEMINFOW on x64, including the pre-Windows 2000 size. */
struct menuitem {
	u32 size, mask, type, state, id;
	HANDLE sub, checked, unchecked;
	u64 data;
	wc *text;
	u32 length;
	HANDLE image;
};

static W BOOL
GetMenuItemInfoW(HANDLE h, u32 id, BOOL pos, struct menuitem *out)
{
	struct entry *e;
	u32 mask, n;
	LOCKED;

	if (!out || (out->size != 72 && out->size != 80))
		return fail(ERROR_INVALID_PARAMETER);
	if (!(e = item(h, id, pos ? BYPOS : 0)))
		return fail(1456);
	mask = out->mask;
	if (mask & 1)
		out->state = e->flags & 0x108b;
	if (mask & 2)
		out->id = e->id;
	if (mask & 4)
		out->sub = e->sub;
	if (mask & 8) {
		out->checked = e->checked;
		out->unchecked = e->unchecked;
	}
	if (mask & 32)
		out->data = e->data;
	if ((mask & 128) && out->size == 80)
		out->image = e->image;
	if (mask & (16 | 256))
		out->type = e->flags & 0x6b64;
	if (mask & (16 | 64)) {
		n = len16(e->text);
		if (out->text && out->length) {
			n = MIN(out->length - 1, n);
			memcpy(out->text, e->text, n * 2);
			out->text[n] = 0;
		}
		out->length = n;
	}
	return 1;
}

static BOOL
set_info(HANDLE h, u32 id, int pos, const struct menuitem *a, int insert)
{
	struct menu *m, *sub = NULL, *p;
	struct entry *e;
	u32 mask;
	wc *copy = NULL;
	int at, depth = 0;
	LOCKED;

	if (!a || (a->size != 72 && a->size != 80))
		return fail(ERROR_INVALID_PARAMETER);
	mask = a->mask;

	m = lookup(h, id, pos ? BYPOS : 0, &at);
	if (!m) {
		if (!insert || !(m = thing_of(h, G_MENU)))
			return fail(1456);
		at = m->n;
	}
	if ((mask & 4) && a->sub) {
		sub = thing_of(a->sub, G_MENU);
		if (!sub || (sub->parent && (insert || m->items[at].sub != a->sub)))
			return fail(ERROR_INVALID_HANDLE);
		for (p = m; p; p = thing_of(p->parent, G_MENU))
			if (p == sub || ++depth > 64)
				return fail(ERROR_INVALID_PARAMETER);
	}
	if (insert || (mask & (16 | 64))) {
		const wc *s = ((mask & 64) || ((mask & 16) && !(a->type & 260))) &&
		    a->text ? a->text : u"";
		size_t size = (len16(s) + 1) * 2;

		if (!(copy = malloc(size)))
			die("out of memory");
		memcpy(copy, s, size);
	}
	if (insert) {
		m->items = realloc(m->items, (m->n + 1UL) * sizeof(*e));
		if (!m->items)
			die("out of memory");
		e = m->items + at;
		memmove(e + 1, e, (m->n - at) * sizeof(*e));
		memset(e, 0, sizeof(*e));
		m->n++;
	}
	e = m->items + at;
	if (copy) {
		free(e->text);
		e->text = copy;
	}
	if ((mask & 16) && (a->type & 256))
		e->data = (u64)a->text;
	if ((mask & 16) && (a->type & 4))
		e->image = (HANDLE)a->text;
	if (mask & 1)
		e->flags = (e->flags & ~0x108b) | (a->state & 0x108b);
	if (mask & 2)
		e->id = a->id;
	if (mask & 4) {
		p = thing_of(e->sub, G_MENU);
		if (p)
			p->parent = NULL;
		if (sub)
			sub->parent = m->t.h;
		e->sub = a->sub;
		e->flags = (e->flags & ~POPUP) | (sub ? POPUP : 0);
	}
	if (mask & 8) {
		e->checked = a->checked;
		e->unchecked = a->unchecked;
	}
	if (mask & 32)
		e->data = a->data;
	if ((mask & 128) && a->size == 80)
		e->image = a->image;
	if (mask & (16 | 256))
		e->flags = (e->flags & ~0x6b64) | (a->type & 0x6b64);
	return 1;
}

static W BOOL SetMenuItemInfoW(HANDLE h, u32 id, BOOL pos, struct menuitem *a)
{ return set_info(h, id, pos, a, 0); }
static W BOOL InsertMenuItemW(HANDLE h, u32 id, BOOL pos, struct menuitem *a)
{ return set_info(h, id, pos, a, 1); }

static BOOL
edit_entry(HANDLE h, u32 where, u32 flags, u64 id, wc *s, int insert)
{
	struct menuitem a = { .size = 80, .mask = 1 | 2 | 4 | 16, .type = flags,
	    .state = flags, .text = s, .id = id,
	    .sub = flags & POPUP ? (HANDLE)id : NULL };

	if (!s && !a.sub)
		a.type |= SEP;
	return set_info(h, where, flags & BYPOS, &a, insert);
}
static W BOOL InsertMenuW(HANDLE h, u32 at, u32 f, u64 id, wc *s)
{ return edit_entry(h, at, f, id, s, 1); }
static W BOOL ModifyMenuW(HANDLE h, u32 at, u32 f, u64 id, wc *s)
{ return edit_entry(h, at, f, id, s, 0); }

static W BOOL
RemoveMenu(HANDLE h, u32 id, u32 flags)
{
	struct entry *e;
	struct menu *sub;
	LOCKED;

	if (!(e = item(h, id, flags)))
		return 0;
	if ((sub = thing_of(e->sub, G_MENU)))
		sub->parent = NULL;
	e->sub = NULL;
	return DeleteMenu(h, id, flags);
}

static W BOOL
SetMenuItemBitmaps(HANDLE h, u32 id, u32 flags, HANDLE unchecked, HANDLE checked)
{
	struct menuitem a = { .size = 80, .mask = 8, .checked = checked,
	    .unchecked = unchecked };

	return set_info(h, id, flags & BYPOS, &a, 0);
}

struct menu_info {
	u32 size, mask, style, height;
	HANDLE background;
	u32 help;
	u64 data;
};
static W BOOL
SetMenuInfo(HANDLE h, const struct menu_info *a)
{
	struct menu *m;
	int i;
	LOCKED;

	if (!a || a->size != sizeof(*a) || !(m = thing_of(h, G_MENU)))
		return fail(ERROR_INVALID_PARAMETER);
	if (a->mask & 0x10)
		m->style = a->style;
	if (a->mask & 1)
		m->height = a->height;
	if (a->mask & 2)
		m->background = a->background;
	if (a->mask & 4)
		m->help = a->help;
	if (a->mask & 8)
		m->data = a->data;
	if (a->mask & 0x80000000)
		for (i = 0; i < m->n; i++)
			if (m->items[i].sub)
				SetMenuInfo(m->items[i].sub, a);
	return 1;
}

static W BOOL
GetMenuInfo(HANDLE h, struct menu_info *a)
{
	struct menu *m;
	LOCKED;

	if (!a || a->size != sizeof(*a) || !(m = thing_of(h, G_MENU)))
		return fail(ERROR_INVALID_PARAMETER);
	if (a->mask & 0x10)
		a->style = m->style;
	if (a->mask & 1)
		a->height = m->height;
	if (a->mask & 2)
		a->background = m->background;
	if (a->mask & 4)
		a->help = m->help;
	if (a->mask & 8)
		a->data = m->data;
	return 1;
}

static W HANDLE
GetSystemMenu(HANDLE h, BOOL revert)
{
	struct window *w;
	LOCKED;

	if (!(w = window_of(h)) || !(w->style & 0x80000))
		return NULL;
	if (revert) {
		if (w->system_menu)
			DestroyMenu(w->system_menu);
		w->system_menu = NULL;
		return NULL;
	}
	if (!w->system_menu) {
		w->system_menu = CreateMenu();
		AppendMenuW(w->system_menu, 0, 0xf060, u"&Close\tAlt+F4");
	}
	return w->system_menu;
}

static W BOOL
TrackPopupMenuEx(HANDLE menu, u32 flags, int x, int y, HANDLE owner, void *params)
{
	struct window *w = window_of(owner), *root, *popup;
	struct tracking t = { .flags = flags };
	POINT pt;
	MSG msg;

	if (!w || !thing_of(menu, G_MENU) || !connect_display())
		return 0;
	root = root_of(w);
	pt = origin(w);
	if (!(flags & 0x80))
		tell(w, 0x117, (u64)menu, 0);
	if (window_of(owner) != w)
		return 0;
	popup = popup_at(w, menu, x - root->r.left - pt.x,
	    y - root->r.top - pt.y, &t);
	if (!popup)
		return 0;
	while (window_of(t.h) && wait_message(&msg)) {
		if (msg.message == 0x100 && msg.wParam == 27)
			break;
		translate(&msg);
		dispatch(&msg);
	}
	if ((popup = window_of(t.h)))
		destroy(popup);
	if (flags & 0x100)
		return t.command;
	if (t.command && !(flags & 0x80) && window_of(owner) == w)
		post(w, w->system_menu == menu ? 0x112 : 0x111, t.command, 0);
	return 1;
}
static W BOOL
TrackPopupMenu(HANDLE h, u32 flags, int x, int y, int reserved, HANDLE w, const RECT *area)
{ return TrackPopupMenuEx(h, flags, x, y, w, NULL); }

const struct export menu_exports[] = {
	F(GetSystemMenu), F(GetMenuInfo), F(SetMenuInfo), F(TrackPopupMenu), F(TrackPopupMenuEx),
	F(GetMenuItemInfoW), F(SetMenuItemInfoW), F(InsertMenuItemW),
	F(InsertMenuW), F(ModifyMenuW), F(RemoveMenu), F(SetMenuItemBitmaps),
	F(CreateMenu), { "CreatePopupMenu", CreateMenu }, F(DestroyMenu),
	F(LoadMenuW), F(LoadMenuA), F(GetMenu), F(SetMenu), F(DrawMenuBar),
	F(AppendMenuW), F(AppendMenuA), F(DeleteMenu), F(GetMenuItemCount),
	F(GetMenuItemID), F(GetMenuState), F(GetMenuStringW), F(GetMenuStringA),
	F(GetSubMenu), F(EnableMenuItem), F(CheckMenuItem), F(CheckMenuRadioItem), END
};
