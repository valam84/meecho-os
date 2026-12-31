/* The common file dialogs. Each picker owns its directory, so a cancelled
 * dialog never changes the process working directory. */
#include "gui.h"
#include <sys/stat.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

W int MessageBoxW(HANDLE, const wc *, const wc *, u32);

struct ofn {
	u32 size;
	HANDLE owner, instance;
	const void *filter;
	void *custom;
	u32 max_custom, index;
	void *file;
	u32 max;
	void *title;
	u32 title_max;
	const void *initial, *caption;
	u32 flags;
	u16 offset, extension;
	const void *suffix;
};

struct picker {
	struct ofn *ofn;
	HANDLE h, location, list, edit;
	int wide, save, result;
	char *dir;
	wc *pattern;
};

static __thread u32 dialog_error;
static W u32 CommDlgExtendedError(void) { return dialog_error; }

static char *
string(struct picker *p, const void *s)
{
	return !s ? NULL : p->wide ? dup8(s) : strdup(s);
}

static char *
join_path(const char *dir, const char *name)
{
	char *s;

	if (asprintf(&s, "%s\\%s", dir, name) < 0)
		die("out of memory");
	return s;
}

static BOOL
browse(struct picker *p, const char *name)
{
	struct dirent *e;
	struct stat st;
	char *dir = full_path(name), *path = unix_path(dir);
	DIR *d = opendir(path);
	wc *text;

	free(path);
	if (!d) {
		free(dir);
		return 0;
	}
	free(p->dir);
	p->dir = dir;
	text = dup16(dir);
	send_to(p->location, 12, 0, (i64)text);
	free(text);
	send_to(p->list, 0x184, 0, 0);
	while ((e = readdir(d)) != NULL) {
		char *s;
		int folder;

		if (!strcmp(e->d_name, "."))
			continue;
		s = join_path(dir, e->d_name);
		path = unix_path(s);
		free(s);
		folder = !stat(path, &st) && S_ISDIR(st.st_mode);
		free(path);
		s = folder ? join_path(e->d_name, "") : strdup(e->d_name);
		text = dup16(s);
		free(s);
		if (folder || !p->pattern || match_spec(text, p->pattern))
			send_to(p->list, 0x180, 0, (i64)text);
		free(text);
	}
	closedir(d);
	send_to(p->edit, 12, 0, (i64)u"");
	return 1;
}

static size_t
units(struct picker *p, const char *s, size_t n)
{
	return p->wide ? to16(s, n, NULL, 0) : n;
}

static void
copy_name(struct picker *p, const char *s, void *out, u32 room)
{
	size_t len = strlen(s);

	if (!out || !room)
		return;
	if (p->wide) {
		size_t n = to16(s, len, out, room - 1);
		((wc *)out)[MIN(n, room - 1)] = 0;
	} else {
		len = MIN(len, room - 1);
		memcpy(out, s, len);
		((char *)out)[len] = 0;
	}
}

static void
accept_file(struct picker *p)
{
	struct ofn *f = p->ofn;
	int n = send_to(p->edit, 14, 0, 0);
	wc *value = calloc(n + 1, 2);
	char *name;
	char *s, *full, *path, *base, *dot, *suffix;
	struct stat st;
	size_t need;
	int exists;

	if (!value)
		die("out of memory");
	send_to(p->edit, 13, n + 1, (i64)value);
	name = dup8(value);
	free(value);
	if (!name || !*name) {
		free(name);
		return;
	}
	s = *name == '\\' || *name == '/' || name[1] == ':' ?
	    strdup(name) : join_path(p->dir, name);
	full = full_path(s);
	free(s);
	free(name);
	if (browse(p, full))
		goto done;
	base = strrchr(full, '\\');
	base = base ? base + 1 : full;
	suffix = string(p, f->suffix);
	if (suffix && *suffix && !strchr(base, '.')) {
		if (asprintf(&s, "%s.%s", full, suffix) < 0)
			die("out of memory");
		base = s + (base - full);
		free(full);
		full = s;
	}
	free(suffix);
	path = unix_path(full);
	exists = !stat(path, &st);
	if (!exists && (f->flags & 0x1000)) {
		MessageBoxW(p->h, u"File not found.", u"Open", 0x30);
		free(path);
		goto done;
	}
	if (!exists && (f->flags & 0x800) && (s = strrchr(path, '/')) != NULL) {
		s[1] = 0;
		if (stat(path, &st) || !S_ISDIR(st.st_mode)) {
			MessageBoxW(p->h, u"Directory not found.", u"File name", 0x30);
			free(path);
			goto done;
		}
	}
	free(path);
	if (exists && p->save && (f->flags & 2) &&
	    MessageBoxW(p->h, u"Replace the existing file?", u"Save As", 0x134) != 6)
		goto done;
	need = units(p, full, strlen(full)) + 1;
	if (need > f->max) {
		dialog_error = 0x3003;
		if (f->max >= (p->wide ? 1u : 2u))
			FIELD(u16, f->file, 0) = need;
		p->result = -1;
		goto done;
	}
	copy_name(p, full, f->file, f->max);
	copy_name(p, base, f->title, f->title_max);
	f->offset = units(p, full, base - full);
	dot = strrchr(base, '.');
	f->extension = dot ? units(p, full, dot + 1 - full) : 0;
	p->result = 1;
done:
	free(full);
}

static W i64
picker_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct picker *p = (struct picker *)window_of(h)->user;

	if (p && msg == 0x10) {
		p->result = -1;
		return 0;
	}
	if (p && msg == 0x111) {
		if ((u16)wp == 2)
			p->result = -1;
		if ((u16)wp == 1)
			accept_file(p);
		if ((u16)wp == 3 && ((u16)(wp >> 16) == 1 || (u16)(wp >> 16) == 2)) {
			int i = send_to(p->list, 0x188, 0, 0);
			int n = send_to(p->list, 0x18a, i, 0);
			wc *text;

			if (n < 0)
				return 0;
			text = calloc(n + 1, 2);
			if (!text)
				die("out of memory");
			send_to(p->list, 0x189, i, (i64)text);
			send_to(p->edit, 12, 0, (i64)text);
			free(text);
			if ((u16)(wp >> 16) == 2)
				accept_file(p);
		}
		return 0;
	}
	return default_proc(h, msg, wp, lp);
}

static HANDLE
child(struct picker *p, int id, const wc *cls, const wc *text, u32 style,
    int x, int y, int width, int height)
{
	HANDLE h = create(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y,
	    width, height, p->h, (HANDLE)(u64)id, NULL, NULL);

	send_to(h, 0x30, (u64)stock_font(17)->t.h, 0);
	return h;
}

static BOOL
pick(struct ofn *f, int wide, int save)
{
	static int made;
	struct picker p = { .ofn = f, .wide = wide, .save = save };
	struct window *w, *o;
	HANDLE owner;
	char *dir, *initial, *caption;
	wc *text;
	MSG m;
	int enable = 0;

	dialog_error = 0;
	if (!f || (f->size != 136 && f->size != 152)) {
		dialog_error = 1;
		return 0;
	}
	if (!f->file || !f->max || (f->flags & 0xe0) || !connect_display()) {
		dialog_error = 2;	/* no custom hooks/templates */
		return 0;
	}
	make_controls();
	lock();
	if (!made)
		our_class(u"FilePicker", 8, picker_proc, (HANDLE)16, 0);
	made = 1;
	unlock(NULL);
	caption = string(&p, f->caption);
	text = dup16(caption ? caption : save ? "Save As" : "Open");
	free(caption);
	p.h = create(0, u"FilePicker", text, WS_POPUP | WS_CLIPCHILDREN |
	    0xc80000, (screen_w - 500) / 2, (screen_h - 366) / 3, 500, 366,
	    f->owner, NULL, NULL, NULL);
	free(text);
	if (!(w = window_of(p.h))) {
		dialog_error = 0xffff;
		return 0;
	}
	w->user = (u64)&p;
	p.location = child(&p, 5, u"Static", u"", 0, 12, 10, 476, 22);
	p.list = child(&p, 3, u"ListBox", u"", WS_BORDER | WS_TABSTOP |
	    WS_VSCROLL | 3, 12, 36, 476, 232);
	p.edit = child(&p, 4, u"Edit", u"", WS_BORDER | WS_TABSTOP | 128,
	    12, 278, 476, 26);
	child(&p, 1, u"Button", save ? u"&Save" : u"&Open", WS_TABSTOP | 1,
	    294, 318, 92, 28);
	child(&p, 2, u"Button", u"Cancel", WS_TABSTOP, 396, 318, 92, 28);
	if (f->filter) {
		const void *s = f->filter;
		u32 i;

		for (i = 1; ; i++) {
			size_t n = wide ? len16(s) : strlen(s);

			if (!n)
				break;
			s = (const u8 *)s + (n + 1) * (wide ? 2 : 1);
			if (i >= f->index) {
				char *pattern = string(&p, s);
				p.pattern = dup16(pattern);
				free(pattern);
				f->index = i;
				break;
			}
			s = (const u8 *)s + (wide ? (len16(s) + 1) * 2 : strlen(s) + 1);
		}
	}
	dir = string(&p, f->initial);
	if (!dir || !browse(&p, dir))
		if (!browse(&p, "."))
			p.dir = strdup(".");
	free(dir);
	initial = string(&p, f->file);
	text = dup16(initial);
	send_to(p.edit, 12, 0, (i64)text);
	free(text);
	free(initial);
	o = window_of(f->owner);
	if (o) {
		o = root_of(o);
		enable = !(o->style & WS_DISABLED);
		o->style |= WS_DISABLED;
	}
	owner = o ? o->t.h : NULL;
	show_window(w, 1);
	set_focus(window_of(p.edit));
	send_to(p.edit, 0xb1, 0, -1);
	while (!p.result && wait_message(&m) && window_of(p.h) == w) {
		if (!window_of(m.hwnd) || root_of(window_of(m.hwnd)) != w ||
		    !dialog_key(w, &m)) {
			translate(&m);
			dispatch(&m);
		}
	}
	if (enable && window_of(owner) == o) {
		o->style &= ~WS_DISABLED;
		activate(o);
	}
	if (window_of(p.h) == w)
		destroy(w);
	free(p.pattern);
	free(p.dir);
	return p.result == 1;
}

static W BOOL GetOpenFileNameA(struct ofn *f) { return pick(f, 0, 0); }
static W BOOL GetOpenFileNameW(struct ofn *f) { return pick(f, 1, 0); }
static W BOOL GetSaveFileNameA(struct ofn *f) { return pick(f, 0, 1); }
static W BOOL GetSaveFileNameW(struct ofn *f) { return pick(f, 1, 1); }

const struct export comdlg_exports[] = {
	F(GetOpenFileNameA), F(GetOpenFileNameW), F(GetSaveFileNameA),
	F(GetSaveFileNameW), F(CommDlgExtendedError), END
};
