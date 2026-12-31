/* Common controls and the window subclass helpers. */
#include "gui.h"
#include <stdlib.h>

static W void
InitCommonControls(void)
{
	LOCKED;
	make_controls();
}

static W BOOL
InitCommonControlsEx(const u32 *init)
{
	if (!init || init[0] != 8 || (init[1] & ~0xffffu))
		return 0;
	InitCommonControls();
	return 1;
}

typedef W i64 (*subproc)(HANDLE, u32, u64, i64, u64, u64);
struct subclass {
	struct subclass *next;
	subproc proc;
	u64 id, data;
};

/* Each nested message walks its own chain. Removal from a callback must
 * also advance any suspended walk which would visit the removed entry. */
struct walk {
	struct walk *outer;
	HANDLE hwnd;
	struct subclass *next;
	wndproc base;
	int wide;
};
static __thread struct walk *current_walk;

static W i64
DefSubclassProc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct walk *a = current_walk;
	struct subclass *s;
	struct walk frame;
	i64 r;

	if (!a || a->hwnd != h)
		return default_proc(h, msg, wp, lp);
	if (!(s = a->next))
		return call_proc(a->base, a->wide, h, msg, wp, lp, 1);
	frame = *a;
	frame.outer = a;
	frame.next = s->next;
	current_walk = &frame;
	r = s->proc(h, msg, wp, lp, s->id, s->data);
	current_walk = a;
	return r;
}

static W i64
subclass_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	struct walk frame;
	i64 r;

	if (!w || w->q != my_queue())
		return 0;
	frame = (struct walk){ current_walk, h, w->subclasses, w->base_proc,
	    w->base_wide };
	current_walk = &frame;
	r = DefSubclassProc(h, msg, wp, lp);
	current_walk = frame.outer;
	return r;
}

static struct subclass **
find(struct window *w, subproc f, u64 id)
{
	struct subclass **p;

	for (p = &w->subclasses; *p; p = &(*p)->next)
		if ((*p)->proc == f && (*p)->id == id)
			break;
	return p;
}

static W BOOL
SetWindowSubclass(HANDLE h, subproc f, u64 id, u64 data)
{
	struct window *w = window_of(h);
	struct subclass *s;

	if (!w || !f || w->q != my_queue())
		return 0;
	if (!(s = *find(w, f, id))) {
		if (!(s = malloc(sizeof(*s))))
			return fail(ERROR_NOT_ENOUGH_MEMORY);
		if (!w->subclasses && w->proc != subclass_proc) {
			w->base_proc = w->proc;
			w->base_wide = w->wide;
			w->proc = subclass_proc;
			w->wide = 1;
		}
		*s = (struct subclass){ w->subclasses, f, id, data };
		w->subclasses = s;
	}
	s->data = data;
	return 1;
}

static W BOOL
GetWindowSubclass(HANDLE h, subproc f, u64 id, u64 *data)
{
	struct window *w = window_of(h);
	struct subclass *s;

	if (!w || w->q != my_queue() || !(s = *find(w, f, id)))
		return 0;
	if (data)
		*data = s->data;
	return 1;
}

static void
unlink_subclass(struct subclass **p)
{
	struct subclass *s = *p;
	struct walk *a;

	for (a = current_walk; a; a = a->outer)
		if (a->next == s)
			a->next = s->next;
	*p = s->next;
	free(s);
}

void
drop_subclasses(struct window *w)
{
	while (w->subclasses)
		unlink_subclass(&w->subclasses);
}

static W BOOL
RemoveWindowSubclass(HANDLE h, subproc f, u64 id)
{
	struct window *w = window_of(h);
	struct subclass **p;

	if (!w || w->q != my_queue() || !*(p = find(w, f, id)))
		return 0;
	unlink_subclass(p);
	if (!w->subclasses && w->proc == subclass_proc) {
		w->proc = w->base_proc;
		w->wide = w->base_wide;
	}
	return 1;
}

static W u32
LoadIconWithScaleDown(HANDLE module, const wc *name, int w, int h, HANDLE *out)
{
	if (!out || !name || w < 1 || h < 1)
		return 0x80070057;
	*out = load_icon(module, name, w, h, 0);
	return *out ? 0 : 0x80070716;	/* ERROR_RESOURCE_NAME_NOT_FOUND */
}

const struct export comctl32_exports[] = {
	F(LoadIconWithScaleDown), { "#381", LoadIconWithScaleDown },
	F(InitCommonControls), F(InitCommonControlsEx),
	F(SetWindowSubclass), F(GetWindowSubclass), F(RemoveWindowSubclass),
	F(DefSubclassProc),
	{ "#17", InitCommonControls }, { "#410", SetWindowSubclass },
	{ "#411", GetWindowSubclass }, { "#412", RemoveWindowSubclass },
	{ "#413", DefSubclassProc }, END
};
