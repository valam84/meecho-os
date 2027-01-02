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
};
struct menu {
	struct thing t;
	struct entry *items;
	int n;
	HANDLE parent;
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
	if (flags & (4 | 0x100))
		unsupported("AppendMenu: bitmap or owner-drawn item");
	if (flags & POPUP) {
		if (!(sub = thing_of((HANDLE)id, G_MENU)) || sub->parent)
			return 0;
		for (p = m; p; p = thing_of(p->parent, G_MENU))
			if (p == sub || ++depth > 64)
				return 0;
		sub->parent = h;
	} else if (!s)
		flags |= SEP;
	if (!s)
		s = u"";
	size = (len16(s) + 1) * 2;
	v = realloc(m->items, (m->n + 1UL) * sizeof(*v));
	if (!v || !(copy = malloc(size)))
		die("out of memory");
	memcpy(copy, s, size);
	m->items = v;
	v[m->n++] = (struct entry){ flags, id, sub ? sub->t.h : NULL, copy };
	return 1;
}

static W BOOL
AppendMenuA(HANDLE h, u32 flags, u64 id, const char *s)
{
	wc *p = s && !(flags & (4 | 0x100)) ? dup16(s) : NULL;
	BOOL ok = AppendMenuW(h, flags, id, p);
	free(p);
	return ok;
}

/* A popup's children immediately follow its label. The last entry in
 * each level (including a popup) carries the end bit. */
static HANDLE
read_level(struct reader *r, int depth)
{
	HANDLE h, sub;
	u32 flags, id;
	const wc *s;

	if (depth > 64)
		return NULL;
	h = CreateMenu();
	do {
		flags = read_word(r);
		id = flags & POPUP ? 0 : read_word(r);
		s = field_name(r);
		if (r->bad || (s && (u64)s < 0x10000))
			goto bad;
		sub = flags & POPUP ? read_level(r, depth + 1) : NULL;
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

	if (!p || size < 4)
		return fail(1814), NULL;
	r = (struct reader){ p, p + size, 0 };
	if (read_word(&r) != 0)
		unsupported("LoadMenu: extended template");
	take(&r, read_word(&r));
	return read_level(&r, 0);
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
	return 18 + text_width(f, e->text, len16(e->text));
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
		draw_text(d, e->text, -1, &r, DT_SINGLELINE | DT_CENTER | DT_VCENTER);
		r.left = r.right;
	}
}

static void open_popup(struct window *, HANDLE, int);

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
			draw_text(dc, e->text, -1, &r, DT_SINGLELINE | DT_VCENTER);
		}
		EndPaint(h, ps);
		return 0;
	case 0x201: case 0x215: {
		HANDLE sub = NULL, owner = parent->t.h;
		int command = -1, left = w->r.left;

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
				open_popup(parent, sub, left);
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

static void
open_popup(struct window *w, HANDLE sub, int x)
{
	struct menu *m = thing_of(sub, G_MENU);
	struct window *popup;
	int i, cx = 100;
	HANDLE h;

	if (!m || !m->n)
		return;
	for (i = 0; i < m->n; i++)
		cx = MAX(cx, width(m->items + i) + 32);
	h = create(4, u"MenuPopup", NULL, WS_CHILD | WS_BORDER | WS_CLIPSIBLINGS,
	    MAX(0, MIN(x, client(w).right - cx)), 0, cx, m->n * MENU_HEIGHT + 2,
	    w->t.h, NULL, w->module, NULL);
	if (!(popup = window_of(h)))
		return;
	popup->user = (u64)sub;
	popup->overlay = 1;
	set_pos(popup, NULL, 0, 0, 0, 0, 0x53);
	if (window_of(h) == popup)
		capture(popup);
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
				open_popup(w, e->sub, left);
			else
				post(w, 0x111, (u16)e->id, 0);
			return;
		}
		left = right;
	}
}

const struct export menu_exports[] = {
	F(CreateMenu), { "CreatePopupMenu", CreateMenu }, F(DestroyMenu),
	F(LoadMenuW), F(LoadMenuA), F(GetMenu), F(SetMenu), F(DrawMenuBar),
	F(AppendMenuW), F(AppendMenuA), F(DeleteMenu), F(GetMenuItemCount),
	F(GetMenuItemID), F(GetMenuState), F(GetMenuStringW), F(GetMenuStringA),
	F(GetSubMenu), F(EnableMenuItem), F(CheckMenuItem), F(CheckMenuRadioItem), END
};
