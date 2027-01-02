/* RT_DIALOG. Both forms store coordinates in units of the dialog font. */
#include "gui.h"
#include <stdlib.h>
#include <string.h>

struct dialog {
	HANDLE font;
	int wide, done, xunit, yunit;
	i64 result;
};

static W BOOL
EndDialog(HANDLE h, i64 result)
{
	struct window *w = window_of(h);
	struct dialog *d;

	if (!w || w->class->window_extra < 30 || !(d = w->control))
		return 0;
	d->result = result;
	d->done = 1;
	post(w, 0, 0, 0);	/* wake a modal loop waiting for input */
	return 1;
}

W i64
dialog_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	struct dialog *d = w && w->class->window_extra >= 30 ? w->control : NULL;
	wndproc proc = d ? FIELD(wndproc, w->extra, 8) : NULL;
	i64 v = 0;

	if (!d)
		return default_proc(h, msg, wp, lp);
	if (proc) {
		FIELD(i64, w->extra, 0) = 0;
		v = call_proc(proc, d->wide, h, msg, wp, lp, 1);
		if (window_of(h) != w)
			return v;
	}
	if (msg == 0x82) {
		w->control = NULL;
		if (d->font)
			delete_thing(d->font);
		free(d);
		return default_proc(h, msg, wp, lp);
	}
	if (msg == 0x110 || (v && msg >= 0x132 && msg <= 0x138))
		return v;
	if (v)
		return FIELD(i64, w->extra, 0);
	if (msg == 0x10)
		return post(w, 0x111, 2, 0);	/* IDCANCEL */
	if (msg == 0x31)
		return (i64)d->font;
	return default_proc(h, msg, wp, lp);
}

static int
unit(int v, int scale, int div)
{
	return (v * scale + (v < 0 ? -div : div) / 2) / div;
}

static W BOOL
MapDialogRect(HANDLE h, RECT *r)
{
	struct window *w = window_of(h);
	struct dialog *d;

	if (!w || w->class->window_extra < 30 || !(d = w->control))
		return 0;
	r->left = unit(r->left, d->xunit, 4);
	r->right = unit(r->right, d->xunit, 4);
	r->top = unit(r->top, d->yunit, 8);
	r->bottom = unit(r->bottom, d->yunit, 8);
	return 1;
}

static void
dimensions(struct reader *r, struct dialog *d, int *a)
{
	int i;

	for (i = 0; i < 4; i++)
		a[i] = unit((short)read_word(r), i & 1 ? d->yunit : d->xunit,
		    i & 1 ? 8 : 4);
}

static HANDLE
dialog_font(struct reader *r, int ex)
{
	LOGFONTW lf = { 0 };
	const wc *name;

	lf.height = -unit(read_word(r), 96, 72);
	lf.weight = ex ? read_word(r) : 400;
	if (ex) {
		u16 attrs = read_word(r);
		lf.italic = attrs;
		lf.charset = attrs >> 8;
	}
	name = field_name(r);
	if ((u64)name < 65536)
		return NULL;
	memcpy(lf.face, name, 2 * MIN(len16(name), 31));
	return CreateFontIndirectW(&lf);
}

/* DLGTEMPLATE and DLGTEMPLATEEX, followed by DWORD-aligned items. */
static HANDLE
make_dialog(HANDLE app, const wc *name, HANDLE owner, wndproc proc, i64 arg,
    int wide_, int modal, const u8 *data_)
{
	static const wc *const classes[] = { u"Button", u"Edit", u"Static",
	    u"ListBox", u"ScrollBar", u"ComboBox" };
	u32 size, style, ext, id;
	/* An indirect template has no byte count. Bound the walk even for
	 * a caller-supplied template, whose memory the caller guarantees. */
	const u8 *p = data_ ? data_ : find_resource(app, (wc *)5, name, &size);
	const wc *menu, *title, *cls;
	struct reader r;
	struct dialog *d;
	struct font *font;
	struct window *w;
	HANDLE h, first = NULL, m = NULL;
	int ex, n, a[4], show;

	if (data_)
		size = 16 * 1024 * 1024;
	if (!p || size < 18)
		return fail(1814), NULL;
	r = (struct reader){ p, p + size, 0 };
	ex = FIELD(u32, p, 0) == 0xffff0001;
	if (ex) {
		take(&r, 8);
		ext = read_dword(&r);
		style = read_dword(&r);
	} else {
		style = read_dword(&r);
		ext = read_dword(&r);
	}
	n = read_word(&r);
	take(&r, 8);
	menu = field_name(&r);
	cls = field_name(&r);
	title = field_name(&r);
	if (r.bad || (title && (u64)title < 65536))
		return NULL;
	if (!cls || (u64)cls == 32770)
		cls = u"#32770";
	if ((d = calloc(1, sizeof(*d))) == NULL)
		die("out of memory");
	d->wide = wide_;
	if (style & 0x40)
		d->font = dialog_font(&r, ex);
	lock();
	font = d->font ? thing_of(d->font, G_FONT) : stock_font(17);
	use_font(font);
	d->xunit = (text_width(font, u"ABCDEFGHIJKLMNOPQRSTUVWXYZ"
	    u"abcdefghijklmnopqrstuvwxyz", 52) / 26 + 1) / 2;
	d->yunit = font->ascent + font->descent;
	unlock(NULL);
	{
		struct reader xy = { p + (ex ? 18 : 10), r.end, 0 };
		dimensions(&xy, d, a);
	}
	if (style & 0x800) {	/* DS_CENTER */
		a[0] = (screen_w - a[2]) / 2;
		a[1] = (screen_h - a[3]) / 2;
	}
	show = modal || (style & WS_VISIBLE);
	if (r.bad || (menu && !(m = LoadMenuW(app, menu))))
		goto bad;
	h = create(ext, cls, title, style & ~WS_VISIBLE, a[0], a[1],
	    a[2], a[3] + (m ? MENU_HEIGHT : 0), owner, m, app, NULL);
	if (!(w = window_of(h)))
		goto bad;
	if (w->class->window_extra < 30 || w->control) {
		destroy(w);
		goto bad;
	}
	w->control = d;
	while (n-- > 0) {
		HANDLE c;
		u32 bytes;
		const u8 *data;

		take(&r, -(u64)r.p & 3);
		if (ex) {
			take(&r, 4);
			ext = read_dword(&r);
			style = read_dword(&r);
		} else {
			style = read_dword(&r);
			ext = read_dword(&r);
		}
		dimensions(&r, d, a);
		id = ex ? read_dword(&r) : read_word(&r);
		cls = field_name(&r);
		title = field_name(&r);
		bytes = read_word(&r);
		data = bytes ? take(&r, ex ? bytes : bytes - 2) : NULL;
		if (r.bad || !cls)
			goto abort;
		if ((u64)cls >= 128 && (u64)cls <= 133)
			cls = classes[(u64)cls - 128];
		c = create(ext | 4, cls, title, style | WS_CHILD, a[0], a[1],
		    a[2], a[3], h, (HANDLE)(u64)id, app, __UNCONST(data));
		if (window_of(h) != w)
			return NULL;
		if (!c)
			goto abort;
		if (!first && (style & (WS_VISIBLE | WS_TABSTOP | WS_DISABLED))
		    == (WS_VISIBLE | WS_TABSTOP))
			first = c;
		if (d->font)
			send_to(c, 0x30, (u64)d->font, 0);
		if (window_of(h) != w)
			return NULL;
	}
	FIELD(wndproc, w->extra, 8) = proc;
	if (tell(w, 0x110, (u64)first, arg) && window_of(h) == w &&
	    !d->done && first)
		set_focus(window_of(first));
	if (window_of(h) == w && show && !d->done) {
		HANDLE focus = focused() ? focused()->t.h : NULL;
		show_window(w, 1);
		if (focus && window_of(focus) && root_of(window_of(focus)) == w)
			set_focus(window_of(focus));
	}
	return window_of(h) == w ? h : NULL;
abort:
	destroy(w);
	return NULL;
bad:
	if (d->font)
		delete_thing(d->font);
	free(d);
	return NULL;
}

static i64
modal_dialog(HANDLE app, const wc *name, HANDLE owner, wndproc proc, i64 arg,
    int wide_)
{
	struct window *o = window_of(owner), *w;
	int enable = o && !(o->style & WS_DISABLED);
	HANDLE h;
	MSG msg;
	i64 result = -1;

	if (enable)
		o->style |= WS_DISABLED;
	h = make_dialog(app, name, owner, proc, arg, wide_, 1, NULL);
	if ((w = window_of(h)) != NULL) {
		struct dialog *d = w->control;

		while (window_of(h) == w && !d->done && wait_message(&msg)) {
			struct window *to = window_of(msg.hwnd);
			if (window_of(h) != w)
				break;
			if (to && root_of(to) == w)
				dialog_key(w, &msg);
			else {
				translate(&msg);
				dispatch(&msg);
			}
		}
		if (window_of(h) == w) {
			result = d->result;
			destroy(w);
		}
	}
	if (enable && window_of(owner) == o) {
		o->style &= ~WS_DISABLED;
		activate(o);
	}
	return result;
}

static W HANDLE
CreateDialogIndirectParamW(HANDLE m, const u8 *p, HANDLE o, wndproc f, i64 a)
{
	if (!p)
		return fail(ERROR_INVALID_PARAMETER), NULL;
	return make_dialog(m, NULL, o, f, a, 1, 0, p);
}

static W HANDLE
CreateDialogParamW(HANDLE m, const wc *n, HANDLE o, wndproc f, i64 a)
{ return make_dialog(m, n, o, f, a, 1, 0, NULL); }
static W HANDLE
CreateDialogParamA(HANDLE m, const char *n, HANDLE o, wndproc f, i64 a)
{
	wc *s = resource_wide(n);
	HANDLE h = make_dialog(m, s, o, f, a, 0, 0, NULL);
	resource_drop(s);
	return h;
}
static W i64
DialogBoxParamW(HANDLE m, const wc *n, HANDLE o, wndproc f, i64 a)
{ return modal_dialog(m, n, o, f, a, 1); }
static W i64
DialogBoxParamA(HANDLE m, const char *n, HANDLE o, wndproc f, i64 a)
{
	wc *s = resource_wide(n);
	i64 result = modal_dialog(m, s, o, f, a, 0);
	resource_drop(s);
	return result;
}

static W i64
DefDlgProcA(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	return call_proc(dialog_proc, 1, h, msg, wp, lp, 0);
}

static W u32
GetDialogBaseUnits(void)
{
	struct font *f;
	int x;
	LOCKED;

	f = stock_font(17);
	use_font(f);
	x = text_width(f, u"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz", 52);
	return ((f->ascent + f->descent) << 16) | ((x / 26 + 1) / 2);
}

const struct export dialog_exports[] = {
	F(DefDlgProcA), { "DefDlgProcW", dialog_proc }, F(GetDialogBaseUnits),
	F(CreateDialogIndirectParamW), F(CreateDialogParamW), F(CreateDialogParamA), F(DialogBoxParamW),
	F(DialogBoxParamA), F(EndDialog), F(MapDialogRect), END
};
