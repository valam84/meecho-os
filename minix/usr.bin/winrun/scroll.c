/* Standard window bars and SCROLLBAR share range, thumb and tracking.
 * The owner moves its contents and commits the position in response to
 * WM_HSCROLL / WM_VSCROLL. */
#include "gui.h"

static int *
bar(struct window *w, int which)
{
	if (!w)
		return NULL;
	if (which == 2 && w->class->proc == scroll_proc)
		which = w->style & 1;
	return which == 0 || which == 1 ? w->bars[which] : NULL;
}

static int
last(const int *b)
{
	return b[1] - MAX(0, b[2] - 1);
}

W BOOL
ShowScrollBar(HANDLE h, int which, BOOL show)
{
	struct window *w = window_of(h);
	u32 bits, old;
	RECT r;

	if (!w)
		return 0;
	if (which == 2) {
		if (!bar(w, which))
			return 0;
		show_window(w, !!show);
		return 1;
	}
	if (which != 0 && which != 1 && which != 3)
		return 0;
	bits = which == 0 ? WS_HSCROLL : which == 1 ? WS_VSCROLL :
	    WS_HSCROLL | WS_VSCROLL;
	old = w->style;
	w->style = show ? old | bits : old & ~bits;
	if (old != w->style) {
		layout++;
		r = client(w);
		invalidate(w, NULL, 1, 1);
		tell(w, 5, 0, (u16)r.right | (u32)(u16)r.bottom << 16);
	}
	return 1;
}

W int
SetScrollInfo(HANDLE h, int which, const int *i, BOOL draw)
{
	struct window *w = window_of(h);
	int *b = bar(w, which), result;
	i64 span;

	if (!b || !i || (i[0] != 28 && i[0] != 24))
		return 0;
	if (i[1] & 1) {
		b[0] = i[2];
		b[1] = MAX(i[2], i[3]);
	}
	span = (i64)b[1] - b[0] + 1;
	if (i[1] & 2)
		b[2] = MIN((u32)i[4], 0x7fffffffu);
	b[2] = MIN(b[2], span);
	if (i[1] & 4)
		b[3] = i[5];
	result = b[3] = MAX(b[0], MIN(last(b), b[3]));
	if (draw)
		invalidate(w, NULL, 0, 0);
	if (which != 2 && (i[1] & 3))
		ShowScrollBar(h, which, last(b) > b[0] || (i[1] & 8));
	return result;
}

static W BOOL
GetScrollInfo(HANDLE h, int which, int *i)
{
	struct window *w = window_of(h);
	int *b = bar(w, which);

	if (!b || !i || (i[0] != 28 && i[0] != 24))
		return 0;
	if (i[1] & 1)
		i[2] = b[0], i[3] = b[1];
	if (i[1] & 2)
		i[4] = b[2];
	if (i[1] & 4)
		i[5] = b[3];
	if ((i[1] & 16) && i[0] >= 28)
		i[6] = w->tracking && w->drag >= 0 &&
		    b == bar(w, w->tracking - 1) ? w->track_pos : b[3];
	return 1;
}

static W int
GetScrollPos(HANDLE h, int which)
{
	int *b = bar(window_of(h), which);
	return b ? b[3] : 0;
}

static W int
SetScrollPos(HANDLE h, int which, int v, BOOL draw)
{
	int was = GetScrollPos(h, which), i[] = { 28, 4, 0, 0, 0, v, 0 };

	SetScrollInfo(h, which, i, draw);
	return was;
}

static W BOOL
SetScrollRange(HANDLE h, int which, int lo, int hi, BOOL draw)
{
	int i[] = { 28, 1, lo, hi, 0, 0, 0 };

	if (!bar(window_of(h), which))
		return 0;
	SetScrollInfo(h, which, i, draw);
	return 1;
}

static W BOOL
GetScrollRange(HANDLE h, int which, int *lo, int *hi)
{
	int *b = bar(window_of(h), which);
	if (!b)
		return 0;
	*lo = b[0];
	*hi = b[1];
	return 1;
}

struct track { int length, arrow, start, size, travel; };

static struct track
measure(struct window *w, int v)
{
	RECT r = client(w);
	struct track t;
	int *b = w->bars[v], pos = b[3], room;
	i64 span = (i64)b[1] - b[0] + 1, range = (i64)last(b) - b[0];

	if (w->tracking == v + 1 && w->drag >= 0)
		pos = w->track_pos;
	t.length = v ? r.bottom : r.right;
	t.arrow = MIN(BAR_SIZE, t.length / 2);
	room = t.length - 2 * t.arrow;
	t.size = MIN(room, MAX(8, (i64)room * b[2] / span));
	t.travel = room - t.size;
	t.start = t.arrow + (range ? ((i64)pos - b[0]) * t.travel / range : 0);
	return t;
}

static void
draw_bar(struct window *w, struct dc *d, int v, RECT r)
{
	struct track t = measure(w, v);
	RECT a = r, z = r, thumb = r;
	int i;

	fill(d, &r, 0xf0f0f0);
	if (v) {
		a.bottom = r.top + t.arrow;
		z.top = r.bottom - t.arrow;
		thumb.top += t.start;
		thumb.bottom = thumb.top + t.size;
	} else {
		a.right = r.left + t.arrow;
		z.left = r.right - t.arrow;
		thumb.left += t.start;
		thumb.right = thumb.left + t.size;
	}
	if (last(w->bars[v]) > w->bars[v][0])
		fill(d, &thumb, 0xababab);
	for (i = 0; i < 2; i++) {
		RECT q = i ? z : a;
		int x = (q.left + q.right) / 2, y = (q.top + q.bottom) / 2;
		int k = i ? 1 : -1;
		line(d, x - (v ? 3 : k), y - (v ? k : 3),
		    x + (v ? 0 : 2*k), y + (v ? 2*k : 0), 0x333333);
		line(d, x + (v ? 3 : -k), y + (v ? -k : 3),
		    x + (v ? 0 : 2*k), y + (v ? 2*k : 0), 0x333333);
	}
}

void
draw_bars(struct window *w, struct dc *d)
{
	RECT r = client(w);
	int x = w->edge, y = x + w->menu_height;

	shift(&r, x, y);
	if (w->style & WS_VSCROLL)
		draw_bar(w, d, 1, (RECT){ r.right, y, r.right + BAR_SIZE, r.bottom });
	if (w->style & WS_HSCROLL)
		draw_bar(w, d, 0, (RECT){ x, r.bottom, r.right, r.bottom + BAR_SIZE });
	if ((w->style & (WS_VSCROLL | WS_HSCROLL)) == (WS_VSCROLL | WS_HSCROLL))
		fill(d, &(RECT){ r.right, r.bottom, r.right + BAR_SIZE,
		    r.bottom + BAR_SIZE }, 0xf0f0f0);
}

static void
notify_scroll(struct window *w, int v, int code)
{
	int ctl = w->class->proc == scroll_proc;
	u32 value = code == 4 || code == 5 ? (u32)(u16)w->track_pos << 16 : 0;

	tell(ctl ? w->parent : w, 0x114 + v, code | value, ctl ? (i64)w->t.h : 0);
}

int
bar_mouse(struct window *w, u32 msg, int x, int y)
{
	int ctl = w->class->proc == scroll_proc;
	int v = w->tracking ? w->tracking - 1 : ctl ? w->style & 1 :
	    x >= client(w).right;
	struct track t = measure(w, v);
	int *b = w->bars[v], p = v ? y : x, code;
	HANDLE h = w->t.h;

	if (msg == 0x201 && !w->tracking && last(b) > b[0]) {
		code = p < t.arrow ? 0 : p >= t.length - t.arrow ? 1 :
		    p < t.start ? 2 : p >= t.start + t.size ? 3 : 5;
		w->tracking = v + 1;
		w->drag = code == 5 ? p - t.start : -1;
		w->track_pos = b[3];
		capture(w);
		if (window_of(h) == w)
			notify_scroll(w, v, code);
	} else if (w->tracking && msg == 0x200 && w->drag >= 0 && t.travel) {
		p = MIN(t.travel, MAX(0, p - t.arrow - w->drag));
		w->track_pos = b[0] + ((i64)last(b) - b[0]) * p / t.travel;
		invalidate(w, NULL, 0, 0);
		notify_scroll(w, v, 5);
	} else if (w->tracking && msg == 0x202) {
		if (w->drag >= 0)
			notify_scroll(w, v, 4);
		if (window_of(h) == w) {
			w->tracking = 0;
			invalidate(w, NULL, 0, 0);
			capture(NULL);
			if (window_of(h) == w)
				notify_scroll(w, v, 8);
		}
	} else
		return 0;
	return 1;
}

W i64
scroll_proc(HANDLE h, u32 msg, u64 wp, i64 lp)
{
	struct window *w = window_of(h);
	u8 ps[72];
	HANDLE dc;
	int code;

	switch (msg) {
	case 0xf: case 0x318:
		dc = wp ? (HANDLE)wp : BeginPaint(h, ps);
		draw_bar(w, thing_of(dc, G_DC), w->style & 1, client(w));
		if (!wp)
			EndPaint(h, ps);
		return 0;
	case 0x87: return 1;
	case 0x201: case 0x200: case 0x202:
		bar_mouse(w, msg, (short)lp, (short)(lp >> 16));
		return 0;
	case 0x100:
		switch (wp) {
		case 0x25: case 0x26: code = 0; break;
		case 0x27: case 0x28: code = 1; break;
		case 0x21: code = 2; break;
		case 0x22: code = 3; break;
		case 0x24: code = 6; break;
		case 0x23: code = 7; break;
		default: return 0;
		}
		notify_scroll(w, w->style & 1, code);
		return 0;
	case 0xe0: return SetScrollPos(h, 2, wp, lp);
	case 0xe1: return GetScrollPos(h, 2);
	case 0xe2: case 0xe6: return SetScrollRange(h, 2, wp, lp, msg == 0xe6);
	case 0xe3: return GetScrollRange(h, 2, (int *)wp, (int *)lp);
	case 0xe9: return SetScrollInfo(h, 2, (int *)lp, wp);
	case 0xea: return GetScrollInfo(h, 2, (int *)lp);
	}
	return default_proc(h, msg, wp, lp);
}

const struct export scroll_exports[] = {
	F(ShowScrollBar), F(SetScrollInfo), F(GetScrollInfo), F(SetScrollPos),
	F(GetScrollPos), F(SetScrollRange), F(GetScrollRange), END
};
