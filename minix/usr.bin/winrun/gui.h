/*
 * What gdi32 (gdi.c, font.c) and user32 (user32.c, msg.c, control.c) share,
 * and their way to the display server (display.c).
 *
 * All of it is under lock(), which is never held while the program's own code
 * runs.  A window that lies on the desktop has a bitmap here that is what the
 * window shows; children draw into their part of it.  display.c copies what
 * has changed to the server.
 */
#ifndef GUI_H
#define GUI_H

#include "winrun.h"
#include <sys/param.h>

typedef struct { int left, top, right, bottom; } RECT;
typedef struct { int x, y; } POINT;
typedef struct { int cx, cy; } SIZE;

/* Points that are in none twice; the order means nothing. */
struct region {
	int n, room;
	RECT *r;
};
#define NO_REGION	((struct region){ 0, 0, NULL })
int	empty(const RECT *);
int	cross(RECT *, const RECT *, const RECT *);	/* 0: they do not */
void	join(RECT *, const RECT *);			/* what holds both */
void	shift(RECT *, int, int);
void	rgn_free(struct region *);
void	rgn_rect(struct region *, const RECT *);
void	rgn_copy(struct region *, const struct region *);
void	rgn_add(struct region *, const RECT *);
void	rgn_cut(struct region *, const RECT *);
void	rgn_and(struct region *, const struct region *);
void	rgn_move(struct region *, int, int);
RECT	rgn_box(const struct region *);

/* Things with a handle.  The numbers of the first ones are Windows'. */
enum { G_PEN = 1, G_BRUSH, G_DC, G_PALETTE = 5, G_FONT = 6, G_BITMAP, G_REGION,
    G_WINDOW = 32, G_ICON, G_ACCEL, G_DEFER, G_MENU, G_CURSOR, G_IMAGES };
struct thing {
	int type;
	int stock;		/* DeleteObject() leaves it alone */
	HANDLE h;
};
HANDLE	name_thing(void *, int);
void	*thing_of(HANDLE, int);		/* type 0: any; NULL: not one */
void	forget_thing(void *);
void	*next_thing(int, u32 *);	/* one after the other, from 0 */

/* Colours: 0x00rrggbb in pixels, 0x00bbggrr in the interface. */
#define SWAP(c)	(((c) & 0xff) << 16 | ((c) & 0xff00) | ((c) >> 16 & 0xff))
#define RGB(r, g, b)	((u32)(r) | (u32)(g) << 8 | (u32)(b) << 16)

struct bitmap {
	struct thing t;
	int w, h, bpp;
	i64 stride;		/* to the row below */
	u8 *bits;		/* the upper row */
	u8 *base;		/* the lowest address; to be freed, or not */
	u64 size;
	int section;		/* made by CreateDIBSection() */
	int upside;		/* the lowest row is first in memory */
	u32 pal[256];
};
struct bitmap *new_bitmap(int, int, int);
void	free_bitmap(struct bitmap *);

struct pen { struct thing t; u32 style; int width; u32 color; };
struct brush {
	struct thing t;
	int style;		/* 0 solid, 1 none, 2 hatched, 3 pattern */
	int hatch;
	u32 color;
	struct bitmap *pattern;
};
struct rgn { struct thing t; struct region r; };

typedef struct {
	int height, width, escapement, orientation, weight;
	u8 italic, underline, strikeout, charset, out, clip, quality, pitch;
	wc face[32];
} LOGFONTW;
struct font {
	struct thing t;
	LOGFONTW lf;
	struct face *face;	/* once it has been used */
	void *size;
	int ascent, descent, average, widest, em;
	struct glyph *glyphs[256];
};
struct glyph {
	struct glyph *next;
	u32 c;
	int advance, left, top, w, h;
	u8 *cover;		/* 0 to 255 for every pixel */
};
int	use_font(struct font *);
struct glyph *glyph_of(struct font *, u32);

struct window;
struct dc {
	struct thing t;
	struct window *win;	/* what it shows, or a memory DC */
	int whole;		/* with the border: GetWindowDC() */
	int kept;		/* CS_OWNDC: ReleaseDC() keeps it */
	int painting;		/* from BeginPaint() */
	struct bitmap *bm;
	int ox, oy;		/* its (0, 0) in the bitmap */
	struct region upd;	/* painting: no more than this */
	struct region vis;	/* what it may touch, in the bitmap */
	struct region clip;	/* what the program lets it, relative */
	int clipped;
	struct region eff;	/* both */
	u32 layout;		/* vis is of this state of the windows */
	int stale;		/* eff has to be made */
	struct dc_state {
		struct pen *pen;
		struct brush *brush;
		struct font *font;
		u32 text, back, dc_pen, dc_brush;
		int opaque, rop, align, poly, stretch, mode, extra, direction;
		POINT at, worg, vorg, borg;
		SIZE wext, vext;
	} s;
	struct saved { struct saved *next; struct dc_state s;
	    struct region clip; int clipped; } *saved;
	int depth;
	struct bitmap *own;	/* the 1x1 one of a new memory DC */
};
struct dc *new_dc(void);
void	free_dc(struct dc *);
void	damaged(struct window *, const RECT *);	/* display.c, in its bitmap */
void	fill(struct dc *, const RECT *, u32);	/* in pixels of the DC */
void	fill_brush(struct dc *, const RECT *, struct brush *);
void	frame(struct dc *, const RECT *, u32);
void	invert(struct dc *, const RECT *);
void	paint_path(struct dc *, const POINT *, int, u32, int, int);
void	line(struct dc *, int, int, int, int, u32);
int	touch_dc(struct dc *);	/* before drawing; 0: nothing to draw on */
void	clip_dc(struct dc *, const RECT *);
void	to_device(struct dc *, POINT *, int);
void	to_logical(struct dc *, POINT *, int);
HANDLE	select_thing(HANDLE, HANDLE);
BOOL	delete_thing(HANDLE);
void	mix_pixel(struct bitmap *, int, int, u32, int);
void	forget_glyphs(struct font *);
void	put_text(struct dc *, int, int, const wc *, int, const int *);
int	text_width(struct font *, const wc *, int);
void	text_at(struct dc *, int, int, const wc *, int);	/* top left */
int	draw_text(struct dc *, const wc *, int, RECT *, u32);
struct font *stock_font(int);
#define BIG_FONT	100		/* not Windows' */
void	copy_bitmap(struct dc *, int, int, struct bitmap *);
u32	pixel_of(const struct bitmap *, int, int);
HANDLE	stock(int);
#define DT_CENTER	1
#define DT_RIGHT	2
#define DT_VCENTER	4
#define DT_BOTTOM	8
#define DT_WORDBREAK	0x10
#define DT_SINGLELINE	0x20
#define DT_EXPANDTABS	0x40
#define DT_NOCLIP	0x100
#define DT_CALCRECT	0x400
#define DT_NOPREFIX	0x800
#define DT_PATH_ELLIPSIS 0x4000
#define DT_END_ELLIPSIS	0x8000
#define DT_HIDEPREFIX	0x100000

/* ---- user32 ---- */

typedef W i64 (*wndproc)(HANDLE, u32, u64, i64);
typedef W void (*timerproc)(HANDLE, u32, u64, u32);

struct class {
	struct class *next;
	wc *name;
	u16 atom;
	u32 style;
	wndproc proc;
	int wide;		/* its procedure speaks UTF-16 */
	int extra, window_extra;
	HANDLE module, icon, cursor, small_icon, background;
	wc *menu;
	u64 data[8];
	int ours;
};

struct queue;
struct prop { struct prop *next; wc *name; HANDLE v; };
struct window {
	struct thing t;
	struct class *class;
	struct queue *q;
	struct window *parent, *owner;
	struct window *child, *next;	/* the uppermost first */
	RECT r;			/* in the parent; of one on the desktop,
				 * where the program believes it to be */
	int edge;		/* the border, on each side */
	u32 style, exstyle;
	wc *text;
	wndproc proc;
	int wide;
	u64 id;			/* or its menu */
	u64 user;
	HANDLE module, system_menu;
	u8 *extra;
	struct region upd;	/* to be painted, in the client area */
	int bars[2][4];		/* the lowest, the highest, a page, now */
	int menu_height, tracking, drag, track_pos;
	int overlay;		/* popup above other client drawing */
	int quiet;		/* WM_SETREDRAW: is not to be drawn */
	int erase, nc;		/* the background and the border too */
	int dying, shown_once, hidden_by_owner;
	struct prop *props;
	struct subclass *subclasses;
	wndproc base_proc;
	int base_wide;
	struct dc *dc;		/* CS_OWNDC */
	void *control;		/* what control.c keeps */
	u64 user_font;		/* STATIC's */
	struct bitmap *picture;
	struct surface *surface;	/* display.c: on the desktop only */
};

#define WS_POPUP	0x80000000u
#define WS_CHILD	0x40000000u
#define WS_VISIBLE	0x10000000u
#define WS_DISABLED	0x08000000u
#define WS_CLIPSIBLINGS	0x04000000u
#define WS_CLIPCHILDREN	0x02000000u
#define WS_BORDER	0x00800000u
#define WS_CAPTION	0x00C00000u
#define WS_VSCROLL	0x00200000u
#define WS_HSCROLL	0x00100000u
#define WS_THICKFRAME	0x00040000u
#define WS_TABSTOP	0x00010000u
#define WS_GROUP	0x00020000u
#define WS_EX_CLIENTEDGE 0x200

extern u32 layout;		/* changes when a window does */
extern struct window *desktop;	/* its children are the windows on it */
struct window *window_of(HANDLE);
struct window *root_of(struct window *);
int	shown(const struct window *);	/* with all that hold it */
POINT	origin(const struct window *);	/* of its client area, in its root's */
RECT	client(const struct window *);	/* at (0, 0) */
void	visible_part(struct dc *);
void	set_pos(struct window *, HANDLE, int, int, int, int, u32);
void	destroy(struct window *);
void	show_window(struct window *, int);
struct window *paintable(struct window *, struct queue *);
void	hide_caret(struct window *);
void	draw_caret(struct window *);
void	invalidate(struct window *, const RECT *, int, int);

/* msg.c */
typedef struct {
	HANDLE hwnd;
	u32 message;
	u64 wParam;
	i64 lParam;
	u32 time;
	POINT pt;
} MSG;
struct queue *my_queue(void);
void	poke(struct queue *);		/* there is something new for it */
i64	tell(struct window *, u32, u64, i64);
i64	send_to(HANDLE, u32, u64, i64);
i64	call_window(struct window *, u32, u64, i64);
void	post_quit(int);
void	queue_ended(void);
void	forget_active(struct window *);
void	capture(struct window *);
void	watch_leave(struct window *);
int	wait_message(MSG *);
void	new_caret(struct window *, int, int);
void	put_caret(struct window *, int, int);
BOOL	post(struct window *, u32, u64, i64);
i64	call_proc(wndproc, int, HANDLE, u32, u64, i64, int);
void	window_gone(struct window *);
i64	run_hook(int, int, u64, i64);
void	set_focus(struct window *);
struct window *focused(void);
struct window *active(void);
void	activate(struct window *);
u32	ticks(void);
int	key_down(int);
int	next_message(MSG *, struct window *, u32, u32, u32);
void	translate(const MSG *);
void	dispatch(const MSG *);
void	set_timer(struct window *, u64, u32, timerproc);
int	kill_timer(struct window *, u64);

/* What the reader of display.c tells the queue of a window's thread. */
enum input_kind { IN_MOVE, IN_LEAVE, IN_BUTTON, IN_WHEEL, IN_KEY, IN_FOCUS,
    IN_SIZE, IN_CLOSE };
struct input {
	struct input *next;
	enum input_kind kind;
	HANDLE root;
	u32 time;
	int x, y;
	u32 code, on, mods;
};
void	put_input(struct window *, const struct input *);
int	asleep(struct queue *);		/* or has just looked */

/* display.c */
int	connect_display(void);		/* 0: there is none */
extern int screen_w, screen_h;
struct bitmap *shown_bitmap(struct window *);
void	open_surface(struct window *);
void	close_surface(struct window *);
void	size_surface(struct window *);
void	cursor_surface(struct window *, u32, HANDLE, POINT);
void	cursor_enter(struct window *, POINT);
int	cursor_rect(HANDLE, POINT, RECT *);
void	paint_cursor(HANDLE, const RECT *, u32 *, int, int);
HANDLE	load_cursor(HANDLE, const wc *, int, int, u32);
void	title_surface(struct window *);
void	limit_surface(struct window *, int, int, int, int);
void	present(int);			/* 1: whatever the hurry */
void	pong(void);

/* control.c */
void	make_controls(void);
void	drop_subclasses(struct window *);
wndproc	control_proc(wndproc);
W i64	default_proc(HANDLE, u32, u64, i64);	/* user32.c */
void	draw_mark(struct dc *, const RECT *, int, int, int);

void	our_class(const wc *, u32, wndproc, HANDLE, int);	/* user32.c */
int	dialog_key(struct window *, MSG *);
void	put_clipboard(const wc *, int);
const wc *get_clipboard(void);
HANDLE	create(u32, const wc *, const wc *, u32, int, int, int, int, HANDLE,
	    HANDLE, HANDLE, void *);
HANDLE	make_accel(const u8 *, int, int);
u32	queue_thread(struct queue *);
struct bitmap *from_dib(const u8 *, const void *, int);

/* resource.c */
void	*find_resource(HANDLE, const wc *, const wc *, u32 *);
extern const struct export gdi32_exports[], font_exports[], msg_exports[],
    window_exports[], control_exports[], resource_exports[],
    msimg32_exports[];

u32	sys_color(int);			/* as the interface has it */
struct brush *sys_brush(int);
struct brush *brush_of(HANDLE);		/* also a colour's number, plus one */

extern const struct export dialog_exports[], menu_exports[],
    scroll_exports[], icon_exports[];
W HANDLE BeginPaint(HANDLE, u8 *);
W BOOL EndPaint(HANDLE, const u8 *);
W HANDLE CreateFontIndirectW(const LOGFONTW *);
W i64	dialog_proc(HANDLE, u32, u64, i64);
W i64	scroll_proc(HANDLE, u32, u64, i64);
W HANDLE LoadMenuW(HANDLE, const wc *);
W BOOL	DestroyMenu(HANDLE);
W BOOL	ShowScrollBar(HANDLE, int, BOOL);
W int	SetScrollInfo(HANDLE, int, const int *, BOOL);
struct icon_info {
	int icon;
	u32 x, y;
	HANDLE mask, color;
};
W int MessageBoxW(HANDLE, const wc *, const wc *, u32);
W u32 RevokeDragDrop(HANDLE);
W HANDLE CopyIcon(HANDLE);
W HANDLE ImageList_Create(int, int, u32, int, int);
W int ImageList_ReplaceIcon(HANDLE, int, HANDLE);
W BOOL GetIconInfo(HANDLE, struct icon_info *);
W BOOL DestroyIcon(HANDLE);
W BOOL ImageList_Draw(HANDLE, int, HANDLE, int, int, u32);
W i64 tree_proc(HANDLE, u32, u64, i64);
W BOOL	DrawIconEx(HANDLE, int, int, HANDLE, int, int, u32, HANDLE, u32);
W HANDLE LoadCursorW(HANDLE, const wc *);
HANDLE	load_icon(HANDLE, const wc *, int, int, u32);
void	draw_bars(struct window *, struct dc *);
int	bar_mouse(struct window *, u32, int, int);
void	draw_menu(struct window *, struct dc *);
void	menu_click(struct window *, int);
void	make_menu_class(void);
#define BAR_SIZE 17
#define MENU_HEIGHT 24

/* Variable-length fields of Windows resources. Stop at the end of this
 * resource even when another one immediately follows it. */
struct reader { const u8 *p, *end; int bad; };
const u8 *take(struct reader *, u32);
u16	read_word(struct reader *);
u32	read_dword(struct reader *);
const wc *field_name(struct reader *);
wc	*resource_wide(const char *);
void	resource_drop(wc *);

#endif
