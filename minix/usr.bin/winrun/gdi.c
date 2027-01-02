/*
 * gdi32: device contexts, pens and brushes, shapes, bitmaps and what is
 * copied between them.  Everything ends in paint() for one colour or pattern
 * and in blit() for pixels; both look at the DC's region and tell the window
 * what has changed.  Text is font.c's.
 */
#include "gui.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- bitmaps ---- */

struct bitmap *
new_bitmap(int w, int h, int bpp)
{
	struct bitmap *b = calloc(1, sizeof(*b));

	if (b == NULL || w <= 0 || h <= 0 || w > 32767 || h > 32767) {
		free(b);
		return NULL;
	}
	b->w = w;
	b->h = h;
	b->bpp = bpp;
	b->stride = ((i64)w * bpp + 31) / 32 * 4;
	b->size = b->stride * h;
	if ((b->base = calloc(1, b->size)) == NULL) {
		free(b);
		return NULL;
	}
	b->bits = b->base;
	b->pal[1] = 0xffffff;
	return b;
}

void
free_bitmap(struct bitmap *b)
{
	if (b->section)
		w_free(b->base);
	else
		free(b->base);
	free(b);
}

static inline u32
get(const struct bitmap *b, int x, int y)
{
	const u8 *p = b->bits + y * b->stride;
	u32 v;

	switch (b->bpp) {
	case 32: return ((const u32 *)p)[x] & 0xffffff;
	case 24: return p[x * 3] | p[x * 3 + 1] << 8 | p[x * 3 + 2] << 16;
	case 16: v = ((const u16 *)p)[x];
		return (v >> 7 & 0xf8) << 16 | (v >> 2 & 0xf8) << 8 |
		    (v << 3 & 0xf8);
	case 8: return b->pal[p[x]];
	case 4: return b->pal[p[x / 2] >> (x & 1 ? 0 : 4) & 15];
	default: return b->pal[p[x / 8] >> (7 - x % 8) & 1];
	}
}

u32
pixel_of(const struct bitmap *b, int x, int y)
{
	return get(b, x, y);
}

static u32
nearest(const struct bitmap *b, u32 c)
{
	static u32 last, at;
	static const struct bitmap *of;
	int i, d, best = 0x7fffffff;

	if (of == b && last == c && b->pal[at] == c)
		return at;
	for (i = 0; i < 1 << b->bpp; i++) {
		int r = (int)(c >> 16) - (int)(b->pal[i] >> 16 & 0xff);
		int g = (int)(c >> 8 & 0xff) - (int)(b->pal[i] >> 8 & 0xff);
		int l = (int)(c & 0xff) - (int)(b->pal[i] & 0xff);

		if ((d = r * r + g * g + l * l) < best) {
			best = d;
			at = i;
		}
	}
	of = b;
	last = c;
	return at;
}

static inline void
put(struct bitmap *b, int x, int y, u32 c)
{
	u8 *p = b->bits + y * b->stride;

	switch (b->bpp) {
	case 32: ((u32 *)p)[x] = c; return;
	case 24:
		p += x * 3;
		p[0] = c;
		p[1] = c >> 8;
		p[2] = c >> 16;
		return;
	case 16:
		((u16 *)p)[x] = (c >> 9 & 0x7c00) | (c >> 6 & 0x3e0) |
		    (c >> 3 & 0x1f);
		return;
	case 8: p[x] = nearest(b, c); return;
	case 4:
		c = nearest(b, c);
		p[x / 2] = x & 1 ? (p[x / 2] & 0xf0) | c :
		    (p[x / 2] & 0x0f) | c << 4;
		return;
	default:
		if (nearest(b, c))
			p[x / 8] |= 0x80 >> x % 8;
		else
			p[x / 8] &= ~(0x80 >> x % 8);
	}
}

/* a of 255 parts of c over what is there. */
static inline u32
mix(u32 c, u32 under, u32 a)
{
	u32 r = (c >> 16 & 0xff) * a + (under >> 16 & 0xff) * (255 - a);
	u32 g = (c >> 8 & 0xff) * a + (under >> 8 & 0xff) * (255 - a);
	u32 b = (c & 0xff) * a + (under & 0xff) * (255 - a);

	return (r + 127) / 255 << 16 | (g + 127) / 255 << 8 | (b + 127) / 255;
}

void
mix_pixel(struct bitmap *b, int x, int y, u32 c, int a)
{
	if (a == 255)
		put(b, x, y, c);
	else if (a != 0)
		put(b, x, y, mix(c, get(b, x, y), a));
}

/* ---- device contexts ---- */

static struct pen the_pens[4] = {
	{ .style = 0, .width = 1, .color = 0xffffff },
	{ .style = 0, .width = 1, .color = 0 },
	{ .style = 5, .width = 1 },
	{ .style = 0, .width = 1 },
};
static struct brush the_brushes[7] = {
	{ .color = 0xffffff }, { .color = 0xc0c0c0 }, { .color = 0x808080 },
	{ .color = 0x404040 }, { .color = 0 }, { .style = 1 }, { .color = 0 },
};

/* GetStockObject()'s numbers. */
HANDLE
stock(int n)
{
	struct thing *t;

	if (n >= 0 && n <= 5)
		t = &the_brushes[n].t;
	else if (n >= 6 && n <= 8)
		t = &the_pens[n - 6].t;
	else if (n >= 10 && n <= 17 && n != 15)
		return stock_font(n)->t.h;
	else if (n == 18)
		t = &the_brushes[6].t;
	else if (n == 19)
		t = &the_pens[3].t;
	else
		return NULL;
	if (t->h == NULL) {
		name_thing(t, n <= 5 || n == 18 ? G_BRUSH : G_PEN);
		t->stock = 1;
	}
	return t->h;
}

struct dc *
new_dc(void)
{
	struct dc *d = calloc(1, sizeof(*d));

	if (d == NULL)
		die("out of memory");
	d->s.pen = thing_of(stock(7), G_PEN);
	d->s.brush = thing_of(stock(0), G_BRUSH);
	d->s.font = stock_font(13);
	d->s.back = 0xffffff;
	d->s.opaque = 1;
	d->s.rop = 13;
	d->s.poly = d->s.mode = d->s.stretch = 1;
	d->s.wext = d->s.vext = (SIZE){ 1, 1 };
	d->stale = 1;
	name_thing(d, G_DC);
	return d;
}

void
free_dc(struct dc *d)
{
	struct saved *s;

	while ((s = d->saved) != NULL) {
		d->saved = s->next;
		rgn_free(&s->clip);
		free(s);
	}
	rgn_free(&d->upd);
	rgn_free(&d->vis);
	rgn_free(&d->clip);
	rgn_free(&d->eff);
	if (d->own != NULL)
		free_bitmap(d->own);
	forget_thing(d);
	free(d);
}

void
clip_dc(struct dc *d, const RECT *r)
{
	struct region g = NO_REGION;

	rgn_rect(&g, r);
	if (d->clipped)
		rgn_and(&d->clip, &g);
	else
		rgn_copy(&d->clip, &g);
	rgn_free(&g);
	d->clipped = 1;
	d->stale = 1;
}

int
touch_dc(struct dc *d)
{
	if (d->win != NULL && d->layout != layout) {
		visible_part(d);
		d->layout = layout;
		d->stale = 1;
	}
	if (d->bm == NULL)
		return 0;
	if (d->stale) {
		if (d->win == NULL)
			rgn_rect(&d->vis, &(RECT){ 0, 0, d->bm->w, d->bm->h });
		rgn_copy(&d->eff, &d->vis);
		if (d->clipped) {
			struct region g = NO_REGION;

			rgn_copy(&g, &d->clip);
			rgn_move(&g, d->ox, d->oy);
			rgn_and(&d->eff, &g);
			rgn_free(&g);
		}
		d->stale = 0;
	}
	return d->eff.n > 0;
}

static int
scale(i64 v, int num, int den)
{
	if (den == num || den == 0)
		return v;
	v *= num;
	return (v < 0) == (den < 0) ? (v + den / 2) / den : (v - den / 2) / den;
}

void
to_device(struct dc *d, POINT *p, int n)
{
	for (; n-- > 0; p++) {
		p->x = scale(p->x - d->s.worg.x, d->s.vext.cx, d->s.wext.cx) +
		    d->s.vorg.x;
		if ((d->s.direction & 1) && d->bm)
			p->x = d->bm->w - 1 - p->x;
		p->y = scale(p->y - d->s.worg.y, d->s.vext.cy, d->s.wext.cy) +
		    d->s.vorg.y;
	}
}

void
to_logical(struct dc *d, POINT *p, int n)
{
	for (; n-- > 0; p++) {
		if ((d->s.direction & 1) && d->bm)
			p->x = d->bm->w - 1 - p->x;
		p->x = scale(p->x - d->s.vorg.x, d->s.wext.cx, d->s.vext.cx) +
		    d->s.worg.x;
		p->y = scale(p->y - d->s.vorg.y, d->s.wext.cy, d->s.vext.cy) +
		    d->s.worg.y;
	}
}

/* Two corners, the first above and to the left. */
static RECT
device_rect(struct dc *d, int l, int t, int r, int b)
{
	RECT q = { l, t, r, b };

	to_device(d, (POINT *)&q, 2);
	if (q.left > q.right)
		q = (RECT){ q.right, q.top, q.left, q.bottom };
	if (q.top > q.bottom)
		q = (RECT){ q.left, q.bottom, q.right, q.top };
	return q;
}

/* ---- one colour or a pattern ---- */

struct paint {
	int style, hatch;	/* as a brush has them */
	u32 color, back;
	int opaque, rop;
	const struct bitmap *pattern;
	int ox, oy;		/* where the pattern begins, in the bitmap */
};

/* The bits of the ROP's number, less one, answer for pen and paper. */
static inline u32
rop2(int rop, u32 p, u32 d)
{
	u32 v = 0;

	rop--;
	if (rop & 1) v |= ~p & ~d;
	if (rop & 2) v |= ~p & d;
	if (rop & 4) v |= p & ~d;
	if (rop & 8) v |= p & d;
	return v & 0xffffff;
}

/* The brush's colour at a place; -1: nothing there. */
static inline i64
colour_at(const struct paint *p, int x, int y)
{
	int on;

	if (p->style == 0)
		return p->color;
	x -= p->ox;
	y -= p->oy;
	if (p->style == 3) {
		const struct bitmap *b = p->pattern;
		u32 c;

		c = get(b, (x % b->w + b->w) % b->w, (y % b->h + b->h) % b->h);
		if (b->bpp == 1 && !b->section)
			return c ? p->back : p->color;
		return c;
	}
	x &= 0xffff;
	y &= 0xffff;
	switch (p->hatch) {
	case 0: on = y % 8 == 3; break;
	case 1: on = x % 8 == 3; break;
	case 2: on = (x - y) % 8 == 0; break;
	case 3: on = (x + y) % 8 == 7; break;
	case 4: on = y % 8 == 3 || x % 8 == 3; break;
	default: on = (x - y) % 8 == 0 || (x + y) % 8 == 7; break;
	}
	return on ? (i64)p->color : p->opaque ? (i64)p->back : -1;
}

/* r is in pixels of the DC. */
static void
paint(struct dc *d, const RECT *r, const struct paint *p)
{
	RECT q = *r, box, all = { 0, 0, 0, 0 };
	int i, x, y;

	if (p->style == 1 || !touch_dc(d))
		return;
	shift(&q, d->ox, d->oy);
	for (i = 0; i < d->eff.n; i++) {
		if (!cross(&box, &q, &d->eff.r[i]))
			continue;
		join(&all, &box);
		for (y = box.top; y < box.bottom; y++) {
			if (p->style == 0 && p->rop == 13 &&
			    d->bm->bpp == 32) {
				u32 *w = (u32 *)(d->bm->bits +
				    y * d->bm->stride);

				for (x = box.left; x < box.right; x++)
					w[x] = p->color;
				continue;
			}
			for (x = box.left; x < box.right; x++) {
				i64 c = colour_at(p, x, y);

				if (c < 0)
					continue;
				put(d->bm, x, y, p->rop == 13 ? (u32)c :
				    rop2(p->rop, c, get(d->bm, x, y)));
			}
		}
	}
	damaged(d->win, &all);
}

static struct paint
paint_of(struct dc *d, const struct brush *b)
{
	struct paint p = { b->style, b->hatch, b->color, d->s.back,
	    d->s.opaque, d->s.rop, b->pattern, d->ox + d->s.borg.x,
	    d->oy + d->s.borg.y };

	if (b == &the_brushes[6])		/* DC_BRUSH */
		p.color = d->s.dc_brush;
	if (b->style == 3)
		p.color = d->s.text;
	return p;
}

static struct paint
paint_of_pen(struct dc *d)
{
	return (struct paint){ .style = (d->s.pen->style & 15) == 5,
	    .color = d->s.pen == &the_pens[3] ? d->s.dc_pen : d->s.pen->color,
	    .rop = d->s.rop };
}

void
fill(struct dc *d, const RECT *r, u32 color)
{
	struct paint p = { .color = color, .rop = 13 };

	paint(d, r, &p);
}

void
fill_brush(struct dc *d, const RECT *r, struct brush *b)
{
	struct paint p = paint_of(d, b);

	p.rop = 13;
	paint(d, r, &p);
}

void
frame(struct dc *d, const RECT *r, u32 c)
{
	fill(d, &(RECT){ r->left, r->top, r->right, r->top + 1 }, c);
	fill(d, &(RECT){ r->left, r->bottom - 1, r->right, r->bottom }, c);
	fill(d, &(RECT){ r->left, r->top, r->left + 1, r->bottom }, c);
	fill(d, &(RECT){ r->right - 1, r->top, r->right, r->bottom }, c);
}

void
invert(struct dc *d, const RECT *r)
{
	struct paint p = { .rop = 6 };

	paint(d, r, &p);
}

/* ---- lines ---- */

/* The dots of a style, eight pixels for each letter. */
static int
dash(u32 style, int n)
{
	static const char *const of[] = { "x", "xxx_", "x_", "xx_x_",
	    "xx_x_x_" };
	const char *s = of[style];

	return s[n / 4 % strlen(s)] == 'x';
}

/* From a to b, without b itself, as Windows has it. */
static void
thin(struct dc *d, POINT a, POINT b, const struct paint *p, u32 style, int *n)
{
	int dx = abs(b.x - a.x), dy = abs(b.y - a.y);
	int sx = a.x < b.x ? 1 : -1, sy = a.y < b.y ? 1 : -1, i;
	i64 l = MAX(dx, dy);

	if (style == 0 && (dx == 0 || dy == 0)) {
		RECT r = { MIN(a.x, b.x), MIN(a.y, b.y), MAX(a.x, b.x) + 1,
		    MAX(a.y, b.y) + 1 };

		if (dx == 0 && dy == 0)
			return;
		if (dy == 0)
			b.x > a.x ? r.right-- : r.left++;
		else
			b.y > a.y ? r.bottom-- : r.top++;
		paint(d, &r, p);
		return;
	}
	/* Halfway between two pixels it is the upper or the left one. */
	for (i = 0; i < l; i++) {
		int x = a.x + sx * ((2ll * i * dx + l - (sx > 0)) / (2 * l));
		int y = a.y + sy * ((2ll * i * dy + l - (sy > 0)) / (2 * l));

		if (dash(style, (*n)++))
			paint(d, &(RECT){ x, y, x + 1, y + 1 }, p);
	}
}

struct edge { double x0, y0, x1, y1; };
struct shape { struct edge *e; int n, room; };

static void
edge(struct shape *s, double x0, double y0, double x1, double y1)
{
	if (s->n == s->room) {
		s->room = s->room ? s->room * 2 : 32;
		if ((s->e = realloc(s->e, s->room * sizeof(*s->e))) == NULL)
			die("out of memory");
	}
	s->e[s->n++] = (struct edge){ x0, y0, x1, y1 };
}

struct hit { double x; int turn; };
static int
by_x(const void *a, const void *b)
{
	double x = ((const struct hit *)a)->x, y = ((const struct hit *)b)->x;

	return (x > y) - (x < y);
}

/* What is inside: every pixel whose middle is.  winding: or by turns. */
static void
paint_shape(struct dc *d, struct shape *s, int winding, const struct paint *p)
{
	double top = 1e9, bottom = -1e9;
	struct hit *h = malloc((s->n + 1) * sizeof(*h));
	int i, k, n, y, turns, end;

	if (h == NULL)
		die("out of memory");
	for (i = 0; i < s->n; i++) {
		top = MIN(top, MIN(s->e[i].y0, s->e[i].y1));
		bottom = MAX(bottom, MAX(s->e[i].y0, s->e[i].y1));
	}
	if (s->n > 0 && touch_dc(d)) {
		RECT box = rgn_box(&d->eff);

		y = MAX(floor(top), box.top - d->oy);
		end = MIN(ceil(bottom), box.bottom - d->oy);
		for (; y < end; y++) {
			double m = y + .5;

			for (i = n = 0; i < s->n; i++) {
				struct edge *e = &s->e[i];

				if ((e->y0 <= m) == (e->y1 <= m))
					continue;
				h[n].turn = e->y0 < e->y1 ? 1 : -1;
				h[n++].x = e->x0 + (m - e->y0) *
				    (e->x1 - e->x0) / (e->y1 - e->y0);
			}
			qsort(h, n, sizeof(*h), by_x);
			for (i = turns = 0; i < n; i = k) {
				RECT r = { ceil(h[i].x - .5), y, 0, y + 1 };

				if (winding) {
					turns = h[i].turn;
					for (k = i + 1; k < n && turns; k++)
						turns += h[k].turn;
				} else
					k = i + 2;
				r.right = ceil(h[k - 1 < n ? k - 1 : n - 1].x
				    - .5);
				if (!empty(&r))
					paint(d, &r, p);
			}
		}
	}
	free(h);
	free(s->e);
	*s = (struct shape){ NULL, 0, 0 };
}

/* One with thickness: a bar, and round ends. */
static void
thick(struct shape *s, POINT a, POINT b, int width)
{
	double dx = b.x - a.x, dy = b.y - a.y, l = sqrt(dx * dx + dy * dy);
	double r = width / 2., c = r - .1, x0 = a.x + .5, y0 = a.y + .5;
	double x1 = b.x + .5, y1 = b.y + .5, nx, ny;
	int i, n = MIN(64, 8 + width);

	for (i = 0; i < n; i++) {
		double u = 2 * M_PI * i / n, v = 2 * M_PI * (i + 1) / n;

		edge(s, x0 + c * cos(u), y0 + c * sin(u), x0 + c * cos(v),
		    y0 + c * sin(v));
		edge(s, x1 + c * cos(u), y1 + c * sin(u), x1 + c * cos(v),
		    y1 + c * sin(v));
	}
	if (l == 0)
		return;
	nx = -dy / l * r;
	ny = dx / l * r;
	/* Round the same way as the circles are. */
	edge(s, x0 - nx, y0 - ny, x1 - nx, y1 - ny);
	edge(s, x1 - nx, y1 - ny, x1 + nx, y1 + ny);
	edge(s, x1 + nx, y1 + ny, x0 + nx, y0 + ny);
	edge(s, x0 + nx, y0 + ny, x0 - nx, y0 - ny);
}

static int
pen_width(struct dc *d)
{
	int w = abs(scale(d->s.pen->width, d->s.vext.cx, d->s.wext.cx));

	return d->s.pen->width == 0 || w < 1 ? 1 : w;
}

/* n points in pixels; closed: and back to the first. */
static void
polyline(struct dc *d, const POINT *p, int n, int closed)
{
	struct paint k = paint_of_pen(d);
	int i, w = pen_width(d), dots = 0;
	u32 style = d->s.pen->style & 15;

	if (n < 2 || k.style == 1)
		return;
	if (w == 1) {
		for (i = 0; i + 1 < n; i++)
			thin(d, p[i], p[i + 1], &k, style > 4 ? 0 : style,
			    &dots);
		if (closed)
			thin(d, p[n - 1], p[0], &k, style > 4 ? 0 : style,
			    &dots);
		return;
	}
	/* All at once, or a ROP would do its work twice where they meet. */
	struct shape s = { NULL, 0, 0 };

	for (i = 0; i + 1 < n; i++)
		thick(&s, p[i], p[i + 1], w);
	if (closed)
		thick(&s, p[n - 1], p[0], w);
	paint_shape(d, &s, 1, &k);
}

void
line(struct dc *d, int x0, int y0, int x1, int y1, u32 c)
{
	struct paint p = { .color = c, .rop = 13 };
	int n = 0;

	thin(d, (POINT){ x0, y0 }, (POINT){ x1, y1 }, &p, 0, &n);
}

static void
polygons(struct dc *d, const POINT *p, const int *count, int n)
{
	struct shape s = { NULL, 0, 0 };
	struct paint b = paint_of(d, d->s.brush);
	const POINT *q = p;
	int i, k;

	for (i = 0; i < n; q += count[i++])
		for (k = 0; k < count[i]; k++) {
			const POINT *to = &q[(k + 1) % count[i]];

			edge(&s, q[k].x + .5, q[k].y + .5, to->x + .5,
			    to->y + .5);
		}
	paint_shape(d, &s, d->s.poly == 2, &b);
	for (i = 0, q = p; i < n; q += count[i++])
		polyline(d, q, count[i], 1);
}

/* GDI+ supplies its own pen or brush. Leave the selected objects intact. */
void
paint_path(struct dc *d, const POINT *pts, int n, u32 color, int width, int winding)
{
	struct dc_state save = d->s;
	struct pen pen = { .style = width ? 0 : 5, .width = width, .color = color };
	struct brush brush = { .color = color };

	d->s.rop = 13;
	d->s.pen = &pen;
	d->s.brush = &brush;
	d->s.poly = winding ? 2 : 1;
	if (width)
		polyline(d, pts, n, 0);
	else
		polygons(d, pts, &n, 1);
	d->s = save;
}

/*
 * A rectangle with corners of an ellipse w by h: at the row y, how far the
 * edge is from the side.  With w and h the rectangle's own it is an ellipse.
 */
static int
inset(const RECT *r, double w, double h, int y)
{
	double m = y + .5, dy;

	if (w <= 0 || h <= 0)
		return 0;
	if (m < r->top + h / 2)
		dy = r->top + h / 2 - m;
	else if (m > r->bottom - h / 2)
		dy = m - (r->bottom - h / 2);
	else
		return 0;
	dy /= h / 2;
	return dy >= 1 ? w / 2 : lround(w / 2 * (1 - sqrt(1 - dy * dy)));
}

static void
rounded(struct dc *d, RECT r, int w, int h)
{
	struct paint in = paint_of(d, d->s.brush), out = paint_of_pen(d);
	int t = out.style == 1 ? 0 : pen_width(d), y;
	int corners = w == 0 || h == 0;

	if (t == 0) {			/* the pen's share of the pixels */
		r.right--;
		r.bottom--;
	} else if (t > 1 && (d->s.pen->style & 15) != 6) {
		/* The pen goes along the middle of its width. */
		if (corners) {
			POINT p[] = { { r.left, r.top }, { r.right - 1, r.top },
			    { r.right - 1, r.bottom - 1 },
			    { r.left, r.bottom - 1 } };
			int n = 4;

			if (!empty(&r))
				polygons(d, p, &n, 1);
			return;
		}
		r = (RECT){ r.left - t / 2, r.top - t / 2,
		    r.right + (t - 1) / 2, r.bottom + (t - 1) / 2 };
		w += t - 1;
		h += t - 1;
	}
	RECT i = { r.left + t, r.top + t, r.right - t, r.bottom - t };

	w = MIN(w, r.right - r.left);
	h = MIN(h, r.bottom - r.top);
	if (w <= 0 || h <= 0)
		w = h = 0;
	for (y = r.top; y < r.bottom; y++) {
		int a = inset(&r, w, h, y);
		RECT o = { r.left + a, y, r.right - a, y + 1 }, q = o;

		if (y >= i.top && y < i.bottom) {
			int b = inset(&i, w - 2 * t, h - 2 * t, y);

			q.left = MAX(i.left + b, o.left + (t > 0));
			q.right = MIN(i.right - b, o.right - (t > 0));
		} else
			q.right = q.left;
		if (empty(&q)) {
			paint(d, &o, &out);
			continue;
		}
		paint(d, &q, &in);
		paint(d, &(RECT){ o.left, y, q.left, y + 1 }, &out);
		paint(d, &(RECT){ q.right, y, o.right, y + 1 }, &out);
	}
}

static int
bezier(const POINT *c, POINT *out)
{
	double far = abs(c[1].x - c[0].x) + abs(c[1].y - c[0].y) +
	    abs(c[2].x - c[1].x) + abs(c[2].y - c[1].y) +
	    abs(c[3].x - c[2].x) + abs(c[3].y - c[2].y);
	int i, n = MIN(100, 4 + far / 6);

	for (i = 0; i <= n; i++) {
		double t = (double)i / n, u = 1 - t;
		double a = u * u * u, b = 3 * u * u * t, e = 3 * u * t * t,
		    f = t * t * t;

		out[i].x = lround(a * c[0].x + b * c[1].x + e * c[2].x +
		    f * c[3].x);
		out[i].y = lround(a * c[0].y + b * c[1].y + e * c[2].y +
		    f * c[3].y);
	}
	return n + 1;
}

/* Part of an ellipse, against the clock, from one ray to another. */
static int
arc_points(RECT r, POINT a, POINT b, POINT *out)
{
	double cx = (r.left + r.right - 1) / 2., cy = (r.top + r.bottom - 1) / 2.;
	double rx = (r.right - 1 - r.left) / 2., ry = (r.bottom - 1 - r.top) / 2.;
	double from, to;
	int i, n;

	if (rx <= 0 || ry <= 0)
		return 0;
	from = atan2((cy - a.y) / ry, (a.x - cx) / rx);
	to = atan2((cy - b.y) / ry, (b.x - cx) / rx);
	if (to <= from)
		to += 2 * M_PI;
	n = MIN(500, 8 + (rx + ry) * (to - from) / 4);
	for (i = 0; i <= n; i++) {
		double t = from + (to - from) * i / n;

		out[i] = (POINT){ lround(cx + rx * cos(t)),
		    lround(cy - ry * sin(t)) };
	}
	return n + 1;
}

/* ---- pixels from one to another ---- */

static inline u32
rop3(u32 op, u32 p, u32 s, u32 d)
{
	u32 v = 0;

	if (op & 1) v |= ~p & ~s & ~d;
	if (op & 2) v |= ~p & ~s & d;
	if (op & 4) v |= ~p & s & ~d;
	if (op & 8) v |= ~p & s & d;
	if (op & 16) v |= p & ~s & ~d;
	if (op & 32) v |= p & ~s & d;
	if (op & 64) v |= p & s & ~d;
	if (op & 128) v |= p & s & d;
	return v & 0xffffff;
}

struct blend { int on, alpha, own; i64 key; };

/*
 * From q of the bitmap from to r of the DC; either may be turned over, with
 * its right side on the left.  text and back stand for the two colours of a
 * bitmap that has only two, and the source's back for what becomes white.
 */
static void
blit(struct dc *d, RECT r, const struct bitmap *from, RECT q, u32 op,
    u32 source_back, const struct blend *how)
{
	int w = abs(r.right - r.left), h = abs(r.bottom - r.top), i, x, y;
	int sw = q.right - q.left, sh = q.bottom - q.top;
	int two, make_two, needs_p, needs_d;
	struct paint p = paint_of(d, d->s.brush);
	RECT box, all = { 0, 0, 0, 0 }, dst;
	u32 *copy = NULL;
	int left, top, self;

	if (w == 0 || h == 0 || !touch_dc(d))
		return;
	op = op >> 16 & 0xff;
	if (r.left > r.right)
		sw = -sw, q.left = q.right, r.left = r.right;
	if (r.top > r.bottom)
		sh = -sh, q.top = q.bottom, r.top = r.bottom;
	left = r.left + d->ox;
	top = r.top + d->oy;
	dst = (RECT){ left, top, left + w, top + h };
	two = from != NULL && from->bpp == 1 && !from->section;
	make_two = from != NULL && d->bm->bpp == 1 && !d->bm->section && !two;
	if (d->bm->bpp == 1 && two)
		two = 0;
	needs_p = (op >> 4 & 15) != (op & 15);
	needs_d = (op >> 1 & 0x55) != (op & 0x55);
	self = from == d->bm;

	/* The part that will be seen, first aside if it lies under itself. */
	box = rgn_box(&d->eff);
	if (!cross(&all, &box, &dst))
		return;
	if (self && (copy = malloc((u64)w * (all.bottom - all.top) * 4)) ==
	    NULL)
		die("out of memory");
#define SX(x)	(q.left + (sw > 0 ? (i64)((x) - left) * sw / w : \
		    -1 - (i64)((x) - left) * -sw / w))
#define SY(y)	(q.top + (sh > 0 ? (i64)((y) - top) * sh / h : \
		    -1 - (i64)((y) - top) * -sh / h))
	for (y = all.top; self && y < all.bottom; y++)
		for (x = all.left; x < all.right; x++) {
			int sx = SX(x), sy = SY(y);

			copy[(u64)(y - all.top) * w + x - left] =
			    sx < 0 || sy < 0 || sx >= from->w || sy >= from->h
			    ? 0 : get(from, sx, sy);
		}
	for (i = 0; i < d->eff.n; i++) {
		if (!cross(&box, &d->eff.r[i], &dst))
			continue;
		for (y = box.top; y < box.bottom; y++) {
			int sy = from != NULL ? SY(y) : 0;

			if (op == 0xcc && how == NULL && !self && sw == w &&
			    !two && !make_two && from->bpp == 32 &&
			    d->bm->bpp == 32 && sy >= 0 && sy < from->h &&
			    SX(box.left) >= 0 && SX(box.right - 1) < from->w) {
				memcpy((u32 *)(d->bm->bits +
				    y * d->bm->stride) + box.left,
				    (u32 *)(from->bits + sy * from->stride) +
				    SX(box.left), (box.right - box.left) * 4);
				continue;
			}
			for (x = box.left; x < box.right; x++) {
				int sx = from != NULL ? SX(x) : 0;
				u32 s = 0, under = 0, v;
				i64 b = 0;

				if (self)
					s = copy[(u64)(y - all.top) * w + x -
					    left];
				else if (from != NULL && sx >= 0 && sy >= 0 &&
				    sx < from->w && sy < from->h)
					s = get(from, sx, sy);
				else if (from != NULL && how != NULL)
					continue;
				if (two)
					s = s ? d->s.back : d->s.text;
				else if (make_two)
					s = s == source_back ? 0xffffff : 0;
				if (how != NULL && how->key == (i64)s)
					continue;
				if (needs_d || how != NULL)
					under = get(d->bm, x, y);
				if (how != NULL && how->on) {
					u32 a = how->alpha, c;

					if (how->own && from->bpp == 32) {
						c = ((u32 *)(from->bits + sy *
						    from->stride))[sx] >> 24;
						/* Already multiplied by it. */
						a = c * how->alpha / 255;
						v = mix(0, under, a);
						s = mix(s, 0, how->alpha);
#define ADD(n)	MIN(255, (v >> n & 255) + (s >> n & 255)) << n
						v = ADD(16) | ADD(8) | ADD(0);
					} else
						v = mix(s, under, a);
					put(d->bm, x, y, v);
					continue;
				}
				if (needs_p && (b = colour_at(&p, x, y)) < 0)
					continue;
				put(d->bm, x, y, rop3(op, b, s, under));
			}
		}
	}
	free(copy);
	damaged(d->win, &all);
}

/* ---- what programs call ---- */

#define DC_OF(h)	struct dc *d; LOCKED; \
			if ((d = thing_of(h, G_DC)) == NULL) \
				return fail(ERROR_INVALID_HANDLE)
#define DEV(...)	POINT p[] = { __VA_ARGS__ }; to_device(d, p, NELEM(p))

static W HANDLE GetStockObject(int n) { LOCKED; return stock(n); }

static HANDLE
make_pen(u32 style, int width, u32 color)
{
	struct pen *p = calloc(1, sizeof(*p));
	LOCKED;

	if (p == NULL)
		die("out of memory");
	p->style = style;
	p->width = width;
	p->color = SWAP(color);
	return name_thing(p, G_PEN);
}
static W HANDLE CreatePen(int style, int width, u32 color)
{ return make_pen(style, width, color); }
static W HANDLE CreatePenIndirect(const u32 *p)
{ return make_pen(p[0], p[1], p[3]); }
static W HANDLE
ExtCreatePen(u32 style, u32 width, const u32 *brush, u32 n, const u32 *dots)
{ return make_pen(brush[0] == 1 ? 5 : style & 15, width, brush[1]); }

static HANDLE
make_brush(int style, u32 color, int hatch, struct bitmap *pattern)
{
	struct brush *b = calloc(1, sizeof(*b));
	LOCKED;

	if (b == NULL)
		die("out of memory");
	b->style = style;
	b->color = SWAP(color);
	b->hatch = hatch;
	b->pattern = pattern;
	return name_thing(b, G_BRUSH);
}
static W HANDLE CreateSolidBrush(u32 c) { return make_brush(0, c, 0, NULL); }
static W HANDLE CreateHatchBrush(int h, u32 c)
{ return make_brush(2, c, h, NULL); }

static W HANDLE
CreatePatternBrush(HANDLE h)
{
	struct bitmap *b, *own;
	LOCKED;

	if ((b = thing_of(h, G_BITMAP)) == NULL)
		return fail(ERROR_INVALID_HANDLE), NULL;
	if ((own = new_bitmap(b->w, b->h, b->bpp)) == NULL)
		return NULL;
	memcpy(own->base, b->base, b->size);
	memcpy(own->pal, b->pal, sizeof(b->pal));
	if (b->upside) {
		own->bits = own->base + own->stride * (b->h - 1);
		own->stride = -own->stride;
	}
	own->section = 0;
	return make_brush(3, 0, 0, own);
}

static W HANDLE
CreateBrushIndirect(const u32 *b)
{
	if (b[0] == 3)
		return CreatePatternBrush(FIELD(HANDLE, b, 8));
	return make_brush(b[0], b[1], b[2], NULL);
}

static W HANDLE
CreateCompatibleDC(HANDLE like)
{
	struct dc *d;
	LOCKED;

	d = new_dc();
	d->own = d->bm = new_bitmap(1, 1, 1);
	if (d->own == NULL)
		die("out of memory");
	return d->t.h;
}

static W HANDLE
CreateDCW(const wc *driver, const wc *device, const wc *port, const void *mode)
{
	return CreateCompatibleDC(NULL);
}

static W BOOL
DeleteDC(HANDLE h)
{
	DC_OF(h);

	if (d->win == NULL)
		free_dc(d);
	return 1;
}

static int
selected(void *v)
{
	struct dc *d;
	struct saved *s;
	u32 i = 0;

	while ((d = next_thing(G_DC, &i)) != NULL) {
		if (d->bm == v || d->s.pen == v || d->s.brush == v ||
		    d->s.font == v)
			return 1;
		for (s = d->saved; s != NULL; s = s->next)
			if (s->s.pen == v || s->s.brush == v || s->s.font == v)
				return 1;
	}
	return 0;
}

BOOL
delete_thing(HANDLE h)
{
	struct thing *t;
	LOCKED;

	if ((t = thing_of(h, 0)) == NULL)
		return 0;
	if (t->stock)
		return 1;
	if (t->type == G_DC) {
		if (((struct dc *)t)->win == NULL)
			free_dc((struct dc *)t);
		return 1;
	}
	if (t->type >= G_WINDOW)
		return 0;
	/* One that a DC still has goes on living there, without a name. */
	if (selected(t)) {
		if (t->type == G_BITMAP)
			return 0;
		forget_thing(t);
		return 1;
	}
	forget_thing(t);
	if (t->type == G_BITMAP) {
		free_bitmap((struct bitmap *)t);
		return 1;
	}
	if (t->type == G_FONT)
		forget_glyphs((struct font *)t);
	if (t->type == G_BRUSH && ((struct brush *)t)->pattern != NULL)
		free_bitmap(((struct brush *)t)->pattern);
	if (t->type == G_REGION)
		rgn_free(&((struct rgn *)t)->r);
	free(t);
	return 1;
}
static W BOOL DeleteObject(HANDLE h) { return delete_thing(h); }

#define SWITCH_TO(field, v)	do { was = d->s.field->t.h; \
				    d->s.field = v; } while (0)
static W int SelectClipRgn(HANDLE, HANDLE);
HANDLE
select_thing(HANDLE dc, HANDLE h)
{
	struct thing *t;
	HANDLE was = NULL;
	struct dc *d;
	LOCKED;

	if ((d = thing_of(dc, G_DC)) == NULL || (t = thing_of(h, 0)) == NULL)
		return fail(ERROR_INVALID_HANDLE), NULL;
	switch (t->type) {
	case G_PEN: SWITCH_TO(pen, (struct pen *)t); break;
	case G_BRUSH: SWITCH_TO(brush, (struct brush *)t); break;
	case G_FONT: SWITCH_TO(font, (struct font *)t); break;
	case G_REGION:
		return (HANDLE)(u64)SelectClipRgn(dc, h);
	case G_BITMAP:
		if (d->win != NULL)
			return NULL;
		/* The first one has no name until it is asked for. */
		if (d->bm->t.h == NULL) {
			name_thing(d->bm, G_BITMAP);
			d->bm->t.stock = 1;
		}
		was = d->bm->t.h;
		if (d->bm == d->own)
			d->own = NULL;
		d->bm = (struct bitmap *)t;
		d->stale = 1;
		break;
	}
	return was;
}
static W HANDLE SelectObject(HANDLE dc, HANDLE h)
{ return select_thing(dc, h); }

static W HANDLE
GetCurrentObject(HANDLE h, u32 type)
{
	struct dc *d;
	LOCKED;

	if ((d = thing_of(h, G_DC)) == NULL)
		return NULL;
	return type == G_PEN ? d->s.pen->t.h : type == G_BRUSH ?
	    d->s.brush->t.h : type == G_FONT ? d->s.font->t.h :
	    type == G_BITMAP && d->win == NULL ? d->bm->t.h : NULL;
}

static W u32
GetObjectType(HANDLE h)
{
	struct thing *t;
	LOCKED;

	if ((t = thing_of(h, 0)) == NULL || t->type >= G_WINDOW)
		return 0;
	return t->type == G_DC && ((struct dc *)t)->win == NULL ? 10 : t->type;
}

static int
get_object(HANDLE h, int n, u8 *out, int is_wide)
{
	struct { u32 type, w, h, stride; u16 planes, bpp; u32 pad; void *bits;
	    u32 head[10]; u32 masks[3]; u32 pad2; HANDLE file; u32 at; } b;
	struct { u32 style; int width, zero; u32 color; } p;
	struct { u32 style, color; u64 hatch; } r;
	struct bitmap *m;
	struct font *f;
	struct thing *t;
	const void *from;
	int size;
	LOCKED;

	if ((t = thing_of(h, 0)) == NULL)
		return fail(ERROR_INVALID_HANDLE);
	memset(&b, 0, sizeof(b));
	switch (t->type) {
	case G_BITMAP:
		m = (struct bitmap *)t;
		b.w = m->w;
		b.h = m->h;
		b.stride = llabs(m->stride);
		b.planes = 1;
		b.bpp = m->bpp;
		size = 32;
		if (m->section) {
			b.bits = m->base;
			b.head[0] = 40;
			b.head[1] = m->w;
			b.head[2] = m->h;
			b.head[3] = 1 | m->bpp << 16;
			b.head[5] = m->size;
			if (n >= 104)
				size = 104;
		}
		from = &b;
		break;
	case G_PEN:
		p.style = ((struct pen *)t)->style;
		p.width = ((struct pen *)t)->width;
		p.zero = 0;
		p.color = SWAP(((struct pen *)t)->color);
		from = &p;
		size = 16;
		break;
	case G_BRUSH:
		r.style = ((struct brush *)t)->style;
		r.color = SWAP(((struct brush *)t)->color);
		r.hatch = ((struct brush *)t)->hatch;
		from = &r;
		size = 16;
		break;
	case G_FONT:
		f = (struct font *)t;
		size = is_wide ? 92 : 60;
		if (out != NULL && !is_wide && n >= 60) {
			char *s = dup8(f->lf.face);

			memcpy(out, &f->lf, 28);
			strlcpy((char *)out + 28, s, 32);
			free(s);
			return 60;
		}
		from = &f->lf;
		break;
	default:
		return 0;
	}
	if (out == NULL)
		return size;
	size = MIN(size, n);
	memcpy(out, from, size);
	return size;
}
static W int GetObjectW(HANDLE h, int n, void *out)
{ return get_object(h, n, out, 1); }
static W int GetObjectA(HANDLE h, int n, void *out)
{ return get_object(h, n, out, 0); }

/* ---- the state of a DC ---- */

static W int
SaveDC(HANDLE h)
{
	struct saved *s = calloc(1, sizeof(*s));
	DC_OF(h);

	if (s == NULL)
		die("out of memory");
	s->next = d->saved;
	s->s = d->s;
	s->clipped = d->clipped;
	rgn_copy(&s->clip, &d->clip);
	d->saved = s;
	return ++d->depth;
}

static W BOOL
RestoreDC(HANDLE h, int to)
{
	struct saved *s;
	DC_OF(h);

	if (to < 0)
		to += d->depth + 1;
	if (to < 1 || to > d->depth)
		return 0;
	while (d->depth >= to) {
		s = d->saved;
		d->saved = s->next;
		d->depth--;
		d->s = s->s;
		d->clipped = s->clipped;
		rgn_free(&d->clip);
		d->clip = s->clip;
		free(s);
	}
	d->stale = 1;
	return 1;
}

#define STATE(set, ask, type, field, bad) \
static W type set(HANDLE h, type v) \
{ \
	struct dc *d; type was; LOCKED; \
	if ((d = thing_of(h, G_DC)) == NULL) return bad; \
	was = d->s.field; d->s.field = v; return was; \
} \
static W type ask(HANDLE h) \
{ \
	struct dc *d; LOCKED; \
	return (d = thing_of(h, G_DC)) == NULL ? bad : d->s.field; \
}
#define COLOR(set, ask, field) \
static W u32 set(HANDLE h, u32 v) \
{ \
	struct dc *d; u32 was; LOCKED; \
	if ((d = thing_of(h, G_DC)) == NULL) return 0xffffffff; \
	was = SWAP(d->s.field); d->s.field = SWAP(v); return was; \
} \
static W u32 ask(HANDLE h) \
{ \
	struct dc *d; LOCKED; \
	return (d = thing_of(h, G_DC)) == NULL ? 0xffffffff : \
	    SWAP(d->s.field); \
}
COLOR(SetTextColor, GetTextColor, text)
COLOR(SetBkColor, GetBkColor, back)
COLOR(SetDCPenColor, GetDCPenColor, dc_pen)
COLOR(SetDCBrushColor, GetDCBrushColor, dc_brush)
STATE(SetROP2, GetROP2, int, rop, 0)
STATE(SetTextAlign, GetTextAlign, u32, align, 0xffffffff)
STATE(SetPolyFillMode, GetPolyFillMode, int, poly, 0)
STATE(SetStretchBltMode, GetStretchBltMode, int, stretch, 0)
STATE(SetTextCharacterExtra, GetTextCharacterExtra, int, extra, 0)

static W int
SetBkMode(HANDLE h, int v)
{
	int was;
	DC_OF(h);

	was = d->s.opaque + 1;
	d->s.opaque = v == 2;
	return was;
}
static W int GetBkMode(HANDLE h) { DC_OF(h); return d->s.opaque + 1; }

static W int
GetDeviceCaps(HANDLE h, int what)
{
	switch (what) {
	case 2: return 1;		/* TECHNOLOGY: DT_RASDISPLAY */
	case 4: return screen_w * 254 / 960;	/* in millimetres */
	case 6: return screen_h * 254 / 960;
	case 8: case 118: return screen_w;
	case 10: case 117: return screen_h;
	case 12: return 32;
	case 14: return 1;
	case 24: return -1;		/* NUMCOLORS */
	case 38: return 0x7e99;		/* RASTERCAPS */
	case 88: case 90: return 96;
	case 104: return 0;
	case 116: return 60;
	default: return 0;
	}
}

static W int
SetMapMode(HANDLE h, int mode)
{
	int was;
	/* Units to an inch; of these, y goes up. */
	static const int per[] = { 0, 0, 254, 2540, 100, 1000, 1440 };
	DC_OF(h);

	was = d->s.mode;
	if (mode < 1 || mode > 8)
		return 0;
	d->s.mode = mode;
	if (mode == 1)
		d->s.wext = d->s.vext = (SIZE){ 1, 1 };
	else if (mode <= 6) {
		d->s.wext = (SIZE){ per[mode], per[mode] };
		d->s.vext = (SIZE){ 96, -96 };
	}
	return was;
}
static W int GetMapMode(HANDLE h) { DC_OF(h); return d->s.mode; }

/* MM_ISOTROPIC: as large as it can be with both sides of one scale. */
static void
even(struct dc *d)
{
	double x, y;

	if (d->s.mode != 7 || d->s.wext.cx == 0 || d->s.wext.cy == 0)
		return;
	x = fabs((double)d->s.vext.cx / d->s.wext.cx);
	y = fabs((double)d->s.vext.cy / d->s.wext.cy);
	if (x > y)
		d->s.vext.cx = lround(d->s.vext.cx * y / x);
	else if (y > x)
		d->s.vext.cy = lround(d->s.vext.cy * x / y);
	if (d->s.vext.cx == 0)
		d->s.vext.cx = 1;
	if (d->s.vext.cy == 0)
		d->s.vext.cy = 1;
}

#define EXTENT(name, get, field) \
static W BOOL name(HANDLE h, int x, int y, SIZE *was) \
{ \
	DC_OF(h); \
	if (was != NULL) *was = d->s.field; \
	if (d->s.mode < 7) return 1; \
	if (x == 0 || y == 0) return 0; \
	d->s.field = (SIZE){ x, y }; even(d); return 1; \
} \
static W BOOL get(HANDLE h, SIZE *v) { DC_OF(h); *v = d->s.field; return 1; }
#define ORIGIN(name, get, by, field) \
static W BOOL name(HANDLE h, int x, int y, POINT *was) \
{ \
	DC_OF(h); \
	if (was != NULL) *was = d->s.field; \
	d->s.field = (POINT){ x, y }; return 1; \
} \
static W BOOL get(HANDLE h, POINT *v) { DC_OF(h); *v = d->s.field; return 1; } \
static W BOOL by(HANDLE h, int x, int y, POINT *was) \
{ \
	DC_OF(h); \
	if (was != NULL) *was = d->s.field; \
	d->s.field.x += x; d->s.field.y += y; return 1; \
}
EXTENT(SetWindowExtEx, GetWindowExtEx, wext)
EXTENT(SetViewportExtEx, GetViewportExtEx, vext)
ORIGIN(SetWindowOrgEx, GetWindowOrgEx, OffsetWindowOrgEx, worg)
ORIGIN(SetViewportOrgEx, GetViewportOrgEx, OffsetViewportOrgEx, vorg)
ORIGIN(SetBrushOrgEx, GetBrushOrgEx, OffsetBrushOrgEx, borg)

static W BOOL LPtoDP(HANDLE h, POINT *p, int n)
{ DC_OF(h); to_device(d, p, n); return 1; }
static W BOOL DPtoLP(HANDLE h, POINT *p, int n)
{ DC_OF(h); to_logical(d, p, n); return 1; }

/* ---- regions ---- */

static HANDLE
make_region(const struct region *g)
{
	struct rgn *r = calloc(1, sizeof(*r));

	if (r == NULL)
		die("out of memory");
	rgn_copy(&r->r, g);
	return name_thing(r, G_REGION);
}

static int kind_of(const struct region *g)
{ return g->n == 0 ? 1 : g->n == 1 ? 2 : 3; }

static W HANDLE
CreateRectRgn(int l, int t, int r, int b)
{
	RECT q = { MIN(l, r), MIN(t, b), MAX(l, r), MAX(t, b) };
	struct region g = NO_REGION;
	HANDLE h;
	LOCKED;

	rgn_rect(&g, &q);
	h = make_region(&g);
	rgn_free(&g);
	return h;
}
static W HANDLE CreateRectRgnIndirect(const RECT *r)
{ return CreateRectRgn(r->left, r->top, r->right, r->bottom); }

static W HANDLE
CreateRoundRectRgn(int l, int t, int r, int b, int w, int h)
{
	RECT q = { l, t, r - 1, b - 1 };
	struct region g = NO_REGION;
	HANDLE made;
	int y;
	LOCKED;

	w = MIN(w, q.right - q.left);
	h = MIN(h, q.bottom - q.top);
	for (y = q.top; y < q.bottom; y++) {
		int a = inset(&q, w, h, y);

		rgn_add(&g, &(RECT){ q.left + a, y, q.right - a, y + 1 });
	}
	made = make_region(&g);
	rgn_free(&g);
	return made;
}
static W HANDLE CreateEllipticRgn(int l, int t, int r, int b)
{ return CreateRoundRectRgn(l, t, r, b, r - l, b - t); }
static W HANDLE CreateEllipticRgnIndirect(const RECT *r)
{ return CreateEllipticRgn(r->left, r->top, r->right, r->bottom); }

static W int
CombineRgn(HANDLE to, HANDLE a, HANDLE b, int how)
{
	struct rgn *t, *x, *y;
	struct region g = NO_REGION, back = NO_REGION;
	int i;
	LOCKED;

	t = thing_of(to, G_REGION);
	x = thing_of(a, G_REGION);
	y = thing_of(b, G_REGION);
	if (t == NULL || x == NULL || (y == NULL && how != 5))
		return 0;
	rgn_copy(&g, &x->r);
	switch (how) {
	case 1: rgn_and(&g, &y->r); break;
	case 2:
		for (i = 0; i < y->r.n; i++)
			rgn_add(&g, &y->r.r[i]);
		break;
	case 3:
		rgn_copy(&back, &y->r);
		for (i = 0; i < x->r.n; i++)
			rgn_cut(&back, &x->r.r[i]);
		/* FALLTHROUGH */
	case 4:
		for (i = 0; i < y->r.n; i++)
			rgn_cut(&g, &y->r.r[i]);
		for (i = 0; i < back.n; i++)
			rgn_add(&g, &back.r[i]);
		break;
	}
	rgn_free(&back);
	rgn_free(&t->r);
	t->r = g;
	return kind_of(&g);
}

static W BOOL
SetRectRgn(HANDLE h, int l, int t, int r, int b)
{
	struct rgn *g;
	LOCKED;

	if ((g = thing_of(h, G_REGION)) == NULL)
		return 0;
	rgn_rect(&g->r, &(RECT){ l, t, r, b });
	return 1;
}

static W int
OffsetRgn(HANDLE h, int x, int y)
{
	struct rgn *g;
	LOCKED;

	if ((g = thing_of(h, G_REGION)) == NULL)
		return 0;
	rgn_move(&g->r, x, y);
	return kind_of(&g->r);
}

static W int
GetRgnBox(HANDLE h, RECT *r)
{
	struct rgn *g;
	LOCKED;

	if ((g = thing_of(h, G_REGION)) == NULL)
		return 0;
	*r = rgn_box(&g->r);
	return kind_of(&g->r);
}

static W BOOL
PtInRegion(HANDLE h, int x, int y)
{
	struct rgn *g;
	RECT p = { x, y, x + 1, y + 1 }, c;
	int i;
	LOCKED;

	if ((g = thing_of(h, G_REGION)) != NULL)
		for (i = 0; i < g->r.n; i++)
			if (cross(&c, &g->r.r[i], &p))
				return 1;
	return 0;
}

static W BOOL
RectInRegion(HANDLE h, const RECT *r)
{
	struct rgn *g;
	RECT c;
	int i;
	LOCKED;

	if ((g = thing_of(h, G_REGION)) != NULL)
		for (i = 0; i < g->r.n; i++)
			if (cross(&c, &g->r.r[i], r))
				return 1;
	return 0;
}

static W BOOL
EqualRgn(HANDLE a, HANDLE b)
{
	struct rgn *x, *y;
	struct region g = NO_REGION;
	int i, k, same = 1;
	LOCKED;

	if ((x = thing_of(a, G_REGION)) == NULL ||
	    (y = thing_of(b, G_REGION)) == NULL)
		return 0;
	for (k = 0; k < 2; k++, y = x, x = thing_of(b, G_REGION)) {
		rgn_copy(&g, &x->r);
		for (i = 0; i < y->r.n; i++)
			rgn_cut(&g, &y->r.r[i]);
		same &= g.n == 0;
	}
	rgn_free(&g);
	return same;
}

static W BOOL
FillRgn(HANDLE h, HANDLE rgn, HANDLE brush)
{
	struct rgn *g;
	struct brush *b;
	struct paint p;
	int i;
	DC_OF(h);

	if ((g = thing_of(rgn, G_REGION)) == NULL || (b = brush_of(brush)) ==
	    NULL)
		return 0;
	p = paint_of(d, b);
	for (i = 0; i < g->r.n; i++) {
		RECT r = g->r.r[i];

		to_device(d, (POINT *)&r, 2);
		paint(d, &r, &p);
	}
	return 1;
}
/* The part within w and h of the outside; an own brush is not taken. */
static W BOOL
FrameRgn(HANDLE h, HANDLE rgn, HANDLE brush, int w, int high)
{
	static const int way[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
	HANDLE in = CreateRectRgn(0, 0, 0, 0), at = CreateRectRgn(0, 0, 0, 0);
	int i;
	BOOL ok;

	if (CombineRgn(in, rgn, NULL, 5) == 0) {
		DeleteObject(in);
		DeleteObject(at);
		return 0;
	}
	for (i = 0; i < 4; i++) {
		CombineRgn(at, rgn, NULL, 5);
		OffsetRgn(at, way[i][0] * w, way[i][1] * high);
		CombineRgn(in, in, at, 1);
	}
	CombineRgn(at, rgn, in, 4);
	ok = FillRgn(h, at, brush);
	DeleteObject(in);
	DeleteObject(at);
	return ok;
}
static W BOOL PaintRgn(HANDLE h, HANDLE rgn)
{ DC_OF(h); return FillRgn(h, rgn, d->s.brush->t.h); }

static W int
ExtSelectClipRgn(HANDLE h, HANDLE rgn, int how)
{
	struct rgn *g;
	struct region all = NO_REGION;
	int i;
	DC_OF(h);

	d->stale = 1;
	if (rgn == NULL) {
		if (how != 5)
			return 0;
		d->clipped = 0;
		d->clip.n = 0;
		return 2;
	}
	if ((g = thing_of(rgn, G_REGION)) == NULL)
		return 0;
	if (!d->clipped && how != 5) {
		rgn_rect(&all, &(RECT){ -32768, -32768, 32767, 32767 });
		rgn_copy(&d->clip, &all);
		rgn_free(&all);
	}
	switch (how) {
	case 1: rgn_and(&d->clip, &g->r); break;
	case 2:
		for (i = 0; i < g->r.n; i++)
			rgn_add(&d->clip, &g->r.r[i]);
		break;
	case 4:
		for (i = 0; i < g->r.n; i++)
			rgn_cut(&d->clip, &g->r.r[i]);
		break;
	case 5: rgn_copy(&d->clip, &g->r); break;
	default: return 0;
	}
	d->clipped = 1;
	return kind_of(&d->clip);
}
static W int SelectClipRgn(HANDLE h, HANDLE rgn)
{ return ExtSelectClipRgn(h, rgn, 5); }

static W int
IntersectClipRect(HANDLE h, int l, int t, int r, int b)
{
	RECT q;
	DC_OF(h);

	q = device_rect(d, l, t, r, b);
	clip_dc(d, &q);
	return kind_of(&d->clip);
}

static W int
ExcludeClipRect(HANDLE h, int l, int t, int r, int b)
{
	RECT q;
	DC_OF(h);

	q = device_rect(d, l, t, r, b);
	if (!d->clipped)
		clip_dc(d, &(RECT){ -32768, -32768, 32767, 32767 });
	rgn_cut(&d->clip, &q);
	d->stale = 1;
	return kind_of(&d->clip);
}

static W int
GetClipBox(HANDLE h, RECT *r)
{
	DC_OF(h);

	touch_dc(d);
	*r = rgn_box(&d->eff);
	shift(r, -d->ox, -d->oy);
	to_logical(d, (POINT *)r, 2);
	return kind_of(&d->eff);
}

static W int
GetClipRgn(HANDLE h, HANDLE rgn)
{
	struct rgn *g;
	DC_OF(h);

	if ((g = thing_of(rgn, G_REGION)) == NULL)
		return -1;
	if (d->clipped)
		rgn_copy(&g->r, &d->clip);
	return d->clipped;
}

static W BOOL
PtVisible(HANDLE h, int x, int y)
{
	RECT q, c;
	int i;
	DC_OF(h);

	DEV({ x, y });
	touch_dc(d);
	q = (RECT){ p->x + d->ox, p->y + d->oy, p->x + d->ox + 1,
	    p->y + d->oy + 1 };
	for (i = 0; i < d->eff.n; i++)
		if (cross(&c, &d->eff.r[i], &q))
			return 1;
	return 0;
}

static W BOOL
RectVisible(HANDLE h, const RECT *r)
{
	RECT q, c;
	int i;
	DC_OF(h);

	q = device_rect(d, r->left, r->top, r->right, r->bottom);
	touch_dc(d);
	shift(&q, d->ox, d->oy);
	for (i = 0; i < d->eff.n; i++)
		if (cross(&c, &d->eff.r[i], &q))
			return 1;
	return 0;
}

/* ---- shapes ---- */

static W BOOL
MoveToEx(HANDLE h, int x, int y, POINT *was)
{
	DC_OF(h);

	if (was != NULL)
		*was = d->s.at;
	d->s.at = (POINT){ x, y };
	return 1;
}
static W BOOL GetCurrentPositionEx(HANDLE h, POINT *p)
{ DC_OF(h); *p = d->s.at; return 1; }

static W BOOL
LineTo(HANDLE h, int x, int y)
{
	DC_OF(h);

	DEV(d->s.at, { x, y });
	polyline(d, p, 2, 0);
	d->s.at = (POINT){ x, y };
	return 1;
}

static POINT *
mapped(struct dc *d, const POINT *p, int n)
{
	POINT *q = malloc((n + 1) * sizeof(*q));

	if (q == NULL)
		die("out of memory");
	memcpy(q, p, n * sizeof(*q));
	to_device(d, q, n);
	return q;
}

static W BOOL
Polyline(HANDLE h, const POINT *p, int n)
{
	POINT *q;
	DC_OF(h);

	q = mapped(d, p, n);
	polyline(d, q, n, 0);
	free(q);
	return 1;
}

static W BOOL
PolylineTo(HANDLE h, const POINT *p, u32 n)
{
	u32 i;
	LOCKED;

	for (i = 0; i < n; i++)
		if (!LineTo(h, p[i].x, p[i].y))
			return 0;
	return 1;
}

static W BOOL
PolyPolyline(HANDLE h, const POINT *p, const u32 *count, u32 n)
{
	u32 i;

	for (i = 0; i < n; p += count[i++])
		if (!Polyline(h, p, count[i]))
			return 0;
	return 1;
}

static W BOOL
PolyPolygon(HANDLE h, const POINT *p, const int *count, int n)
{
	POINT *q;
	int i, all = 0;
	DC_OF(h);

	for (i = 0; i < n; i++)
		all += count[i];
	q = mapped(d, p, all);
	polygons(d, q, count, n);
	free(q);
	return 1;
}
static W BOOL Polygon(HANDLE h, const POINT *p, int n)
{ return PolyPolygon(h, p, &n, 1); }

static W BOOL
PolyBezier(HANDLE h, const POINT *p, u32 n)
{
	POINT *q, *out;
	int k = 0;
	u32 i;
	DC_OF(h);

	q = mapped(d, p, n);
	if ((out = malloc((n / 3 + 1) * 101 * sizeof(*out))) == NULL)
		die("out of memory");
	for (i = 0; i + 3 < n; i += 3)
		k += bezier(q + i, out + k) - 1;
	polyline(d, out, k + 1, 0);
	free(out);
	free(q);
	return 1;
}

static W BOOL
PolyBezierTo(HANDLE h, const POINT *p, u32 n)
{
	POINT *q = malloc((n + 1) * sizeof(*q));
	BOOL ok;
	DC_OF(h);

	if (q == NULL)
		die("out of memory");
	q[0] = d->s.at;
	memcpy(q + 1, p, n * sizeof(*p));
	ok = PolyBezier(h, q, n + 1);
	d->s.at = q[n];
	free(q);
	return ok;
}

static W BOOL
RoundRect(HANDLE h, int l, int t, int r, int b, int w, int high)
{
	DC_OF(h);

	rounded(d, device_rect(d, l, t, r, b),
	    abs(scale(w, d->s.vext.cx, d->s.wext.cx)),
	    abs(scale(high, d->s.vext.cy, d->s.wext.cy)));
	return 1;
}
static W BOOL
Rectangle(HANDLE h, int l, int t, int r, int b)
{ return RoundRect(h, l, t, r, b, 0, 0); }
static W BOOL
Ellipse(HANDLE h, int l, int t, int r, int b)
{
	return RoundRect(h, l, t, r, b, abs(r - l), abs(b - t));
}

/* how: 0 the line alone, 1 with the chord, 2 with the middle. */
static BOOL
arc(HANDLE h, int l, int t, int r, int b, POINT from, POINT to, int how)
{
	POINT pts[512];
	RECT q;
	int n;
	DC_OF(h);

	DEV(from, to);
	q = device_rect(d, l, t, r, b);
	n = arc_points(q, p[0], p[1], pts);
	if (how == 2)
		pts[n++] = (POINT){ (q.left + q.right) / 2,
		    (q.top + q.bottom) / 2 };
	if (how == 0)
		polyline(d, pts, n, 0);
	else
		polygons(d, pts, &n, 1);
	return 1;
}
static W BOOL Arc(HANDLE h, int l, int t, int r, int b, int x0, int y0, int x1,
    int y1)
{ return arc(h, l, t, r, b, (POINT){ x0, y0 }, (POINT){ x1, y1 }, 0); }
static W BOOL Chord(HANDLE h, int l, int t, int r, int b, int x0, int y0,
    int x1, int y1)
{ return arc(h, l, t, r, b, (POINT){ x0, y0 }, (POINT){ x1, y1 }, 1); }
static W BOOL Pie(HANDLE h, int l, int t, int r, int b, int x0, int y0, int x1,
    int y1)
{ return arc(h, l, t, r, b, (POINT){ x0, y0 }, (POINT){ x1, y1 }, 2); }

static W u32
SetPixel(HANDLE h, int x, int y, u32 c)
{
	struct dc *d;
	LOCKED;

	if ((d = thing_of(h, G_DC)) == NULL)
		return 0xffffffff;
	DEV({ x, y });
	fill(d, &(RECT){ p->x, p->y, p->x + 1, p->y + 1 }, SWAP(c));
	return c & 0xffffff;
}
static W BOOL SetPixelV(HANDLE h, int x, int y, u32 c)
{ return SetPixel(h, x, y, c) != 0xffffffff; }

static W u32
GetPixel(HANDLE h, int x, int y)
{
	struct dc *d;
	u32 c;
	LOCKED;

	if ((d = thing_of(h, G_DC)) == NULL)
		return 0xffffffff;
	DEV({ x, y });
	if (!touch_dc(d))
		return 0xffffffff;
	x = p->x + d->ox;
	y = p->y + d->oy;
	if (x < 0 || y < 0 || x >= d->bm->w || y >= d->bm->h)
		return 0xffffffff;
	c = get(d->bm, x, y);
	return SWAP(c);
}

/* Up to the colour, or as far as it goes: a row at a time. */
static W BOOL
ExtFloodFill(HANDLE h, int x, int y, u32 color, u32 how)
{
	struct paint b;
	struct bitmap *seen;
	POINT *todo = NULL;
	int n = 0, room = 0;
	RECT box;
	DC_OF(h);

	DEV({ x, y });
	if (!touch_dc(d))
		return 0;
	color = SWAP(color);
	b = paint_of(d, d->s.brush);
	box = rgn_box(&d->eff);
	if ((seen = new_bitmap(d->bm->w, d->bm->h, 1)) == NULL)
		return 0;
#define FITS(x, y)	((x) >= box.left && (x) < box.right && \
	(y) >= box.top && (y) < box.bottom && !get(seen, x, y) && \
	(get(d->bm, x, y) == color) == (how == 1))
#define LATER(X, Y)	do { \
		if (n == room && (todo = realloc(todo, (room = room * 2 + 64) \
		    * sizeof(*todo))) == NULL) \
			die("out of memory"); \
		todo[n++] = (POINT){ X, Y }; \
	} while (0)
	x = p->x + d->ox;
	y = p->y + d->oy;
	if (!FITS(x, y)) {
		free_bitmap(seen);
		return 0;
	}
	LATER(x, y);
	while (n > 0) {
		int l, r, i, k;

		x = todo[--n].x;
		y = todo[n].y;
		if (!FITS(x, y))
			continue;
		for (l = x; FITS(l - 1, y); l--)
			;
		for (r = x + 1; FITS(r, y); r++)
			;
		for (i = l; i < r; i++)
			put(seen, i, y, 0xffffff);
		for (k = -1; k <= 1; k += 2)
			for (i = l; i < r; i++)
				if (FITS(i, y + k) && (i == l ||
				    !FITS(i - 1, y + k)))
					LATER(i, y + k);
	}
	for (y = box.top; y < box.bottom; y++)
		for (x = box.left; x < box.right; x++)
			if (get(seen, x, y))
				paint(d, &(RECT){ x - d->ox, y - d->oy,
				    x - d->ox + 1, y - d->oy + 1 }, &b);
	free(todo);
	free_bitmap(seen);
	return 1;
}
static W BOOL FloodFill(HANDLE h, int x, int y, u32 c)
{ return ExtFloodFill(h, x, y, c, 0); }

/* ---- bitmaps and copying ---- */

static HANDLE
make_bitmap(int w, int h, int bpp)
{
	struct bitmap *b = new_bitmap(w, h, bpp);

	return b != NULL ? name_thing(b, G_BITMAP) :
	    (fail(ERROR_INVALID_PARAMETER), NULL);
}

static W HANDLE
CreateCompatibleBitmap(HANDLE h, int w, int high)
{
	struct dc *d;
	LOCKED;

	if ((d = thing_of(h, G_DC)) == NULL)
		return fail(ERROR_INVALID_HANDLE), NULL;
	if (w == 0 || high == 0)
		w = high = 1;
	return make_bitmap(w, high, d->win == NULL && d->bm->bpp == 1 ? 1 :
	    32);
}

/* The bits of a DDB have rows of whole 16-bit words. */
static W i64
SetBitmapBits(HANDLE h, u32 n, const u8 *bits)
{
	struct bitmap *b;
	i64 row;
	int y;
	LOCKED;

	if ((b = thing_of(h, G_BITMAP)) == NULL)
		return 0;
	row = ((i64)b->w * b->bpp + 15) / 16 * 2;
	for (y = 0; y < b->h && (y + 1) * row <= n; y++)
		memcpy(b->bits + y * b->stride, bits + y * row, row);
	return y * row;
}

static W i64
GetBitmapBits(HANDLE h, i64 n, u8 *bits)
{
	struct bitmap *b;
	i64 row;
	int y;
	LOCKED;

	if ((b = thing_of(h, G_BITMAP)) == NULL)
		return 0;
	row = ((i64)b->w * b->bpp + 15) / 16 * 2;
	if (bits == NULL)
		return row * b->h;
	for (y = 0; y < b->h && (y + 1) * row <= n; y++)
		memcpy(bits + y * row, b->bits + y * b->stride, row);
	return y * row;
}

static W HANDLE
CreateBitmap(int w, int h, u32 planes, u32 bpp, const void *bits)
{
	HANDLE b;
	LOCKED;

	if (planes != 1)
		return fail(ERROR_INVALID_PARAMETER), NULL;
	b = make_bitmap(w, h, bpp == 1 ? 1 : bpp == 16 || bpp == 24 ||
	    bpp == 8 || bpp == 4 ? (int)bpp : 32);
	if (b != NULL && bits != NULL)
		SetBitmapBits(b, 0x7fffffff, bits);
	return b;
}
static W HANDLE CreateBitmapIndirect(const u8 *b)
{
	return CreateBitmap(FIELD(int, b, 4), FIELD(int, b, 8),
	    FIELD(u16, b, 16), FIELD(u16, b, 18), FIELD(void *, b, 24));
}

/*
 * A DIB: the head and the colours behind it, as a bitmap whose bits are the
 * program's.  RLE and fields other than the usual are not known here.
 */
struct bitmap *
from_dib(const u8 *head, const void *bits, int indexes)
{
	static const u32 usual16[] = { 0xf800, 0x7e0, 0x1f };
	struct bitmap *b = calloc(1, sizeof(*b));
	u32 size = FIELD(u32, head, 0), how, i, n;
	const u8 *colours = head + size;

	if (b == NULL)
		die("out of memory");
	if (size == 12) {
		b->w = FIELD(u16, head, 4);
		b->h = FIELD(u16, head, 6);
		b->bpp = FIELD(u16, head, 10);
		how = n = 0;
	} else {
		b->w = FIELD(int, head, 4);
		b->h = FIELD(int, head, 8);
		b->bpp = FIELD(u16, head, 14);
		how = FIELD(u32, head, 16);
		n = FIELD(u32, head, 32);
	}
	b->upside = b->h > 0;
	b->h = abs(b->h);
	if (how == 3 && b->bpp == 16 && memcmp(size >= 52 ? head + 40 :
	    colours, usual16, 12) == 0)
		b->bpp = 565;
	else if (how == 1 || how == 2)
		unsupported("a compressed bitmap (RLE)");
	if (b->w <= 0 || b->h <= 0) {
		free(b);
		return NULL;
	}
	b->stride = ((i64)b->w * (b->bpp == 565 ? 16 : b->bpp) + 31) / 32 * 4;
	b->size = b->stride * b->h;
	b->base = __UNCONST(bits);
	b->bits = b->base;
	b->section = 1;
	if (b->upside && bits != NULL) {
		b->bits += b->stride * (b->h - 1);
		b->stride = -b->stride;
	} else if (b->upside)
		b->stride = -b->stride;
	if (b->bpp <= 8) {
		if (n == 0 || n > 1U << b->bpp)
			n = 1 << b->bpp;
		for (i = 0; i < n; i++)
			b->pal[i] = indexes ? i * 0x10101 : size == 12 ?
			    (colours[i * 3] | colours[i * 3 + 1] << 8 |
			    colours[i * 3 + 2] << 16) :
			    FIELD(u32, colours, i * 4) & 0xffffff;
	}
	return b;
}

/* As new pixels of 32 bits: for what a program's own memory says. */
static struct bitmap *
unpack(struct bitmap *b)
{
	struct bitmap *n = new_bitmap(b->w, b->h, 32);
	int x, y;

	if (n == NULL)
		return NULL;
	for (y = 0; y < b->h; y++)
		for (x = 0; x < b->w; x++) {
			const u8 *row = b->bits + y * b->stride;
			u32 v;

			if (b->bpp == 565) {
				v = ((const u16 *)row)[x];
				v = (v >> 8 & 0xf8) << 16 |
				    (v >> 3 & 0xfc) << 8 | (v << 3 & 0xf8);
			} else if (b->bpp == 32)
				v = ((const u32 *)row)[x];
			else
				v = get(b, x, y);
			((u32 *)(n->bits + y * n->stride))[x] = v;
		}
	return n;
}

static W HANDLE
CreateDIBSection(HANDLE dc, const u8 *head, u32 usage, void **bits,
    HANDLE file, u32 at)
{
	struct bitmap *b;
	LOCKED;

	if (file != NULL)
		unsupported("CreateDIBSection: in a file mapping");
	if ((b = from_dib(head, NULL, usage == 1)) == NULL)
		return fail(ERROR_INVALID_PARAMETER), NULL;
	if (b->bpp == 565)
		unsupported("CreateDIBSection: 5-6-5 pixels");
	if ((b->base = w_alloc(b->size, 1)) == NULL) {
		free(b);
		return fail(ERROR_NOT_ENOUGH_MEMORY), NULL;
	}
	b->bits = b->upside ? b->base - b->stride * (b->h - 1) : b->base;
	if (bits != NULL)
		*bits = b->base;
	return name_thing(b, G_BITMAP);
}

/* Copy rows of a DIB into a bitmap; the first is the lowest one. */
static W int
SetDIBits(HANDLE dc, HANDLE h, u32 first, u32 n, const u8 *bits,
    const u8 *head, u32 usage)
{
	struct bitmap *b, *from;
	int x, y, k;
	LOCKED;

	if ((b = thing_of(h, G_BITMAP)) == NULL ||
	    (from = from_dib(head, bits, usage == 1)) == NULL)
		return 0;
	for (k = 0; k < (int)n && (int)(first + k) < from->h; k++) {
		/* The rows given begin at bits, whatever the height says. */
		const u8 *row = bits + k * llabs(from->stride);
		struct bitmap one = *from, *out;

		one.h = 1;
		one.bits = __UNCONST(row);
		y = from->upside ? from->h - 1 - (int)(first + k) :
		    (int)first + k;
		if (y >= b->h || (out = unpack(&one)) == NULL)
			continue;
		for (x = 0; x < MIN(b->w, from->w); x++)
			if (b->bpp == 32)
				((u32 *)(b->bits + y * b->stride))[x] =
				    ((u32 *)out->bits)[x];
			else
				put(b, x, y, ((u32 *)out->bits)[x] & 0xffffff);
		free_bitmap(out);
	}
	free(from);
	return k;
}

static W HANDLE
CreateDIBitmap(HANDLE dc, const u8 *head, u32 flags, const void *bits,
    const u8 *info, u32 usage)
{
	int h = abs(FIELD(int, head, 8));
	HANDLE b;
	LOCKED;

	b = make_bitmap(FIELD(int, head, 4), h, 32);
	if (b != NULL && (flags & 4) && bits != NULL)
		SetDIBits(dc, b, 0, h, bits, info, usage);
	return b;
}

static W int
GetDIBits(HANDLE dc, HANDLE h, u32 first, u32 n, u8 *bits, u8 *head, u32 usage)
{
	struct bitmap *b, *to;
	int x, y, k;
	LOCKED;

	if ((b = thing_of(h, G_BITMAP)) == NULL)
		return 0;
	if (FIELD(u16, head, 14) == 0) {	/* what is it like? */
		FIELD(int, head, 4) = b->w;
		FIELD(int, head, 8) = b->h;
		FIELD(u16, head, 12) = 1;
		FIELD(u16, head, 14) = b->bpp;
		FIELD(u32, head, 16) = 0;
		FIELD(u32, head, 20) = b->size;
		return 1;
	}
	if (FIELD(u16, head, 14) <= 8)
		for (k = 0; k < 1 << FIELD(u16, head, 14); k++)
			FIELD(u32, head + FIELD(u32, head, 0), k * 4) =
			    b->bpp <= 8 ? b->pal[k] :
			    (k * 255 / ((1 << FIELD(u16, head, 14)) - 1)) *
			    0x10101;
	FIELD(u32, head, 16) = 0;
	if ((to = from_dib(head, bits, 0)) == NULL)
		return 0;
	FIELD(u32, head, 20) = to->size;
	for (k = 0; bits != NULL && k < (int)n && (int)(first + k) < b->h;
	    k++) {
		struct bitmap one = *to;

		one.h = 1;
		one.bits = bits + k * llabs(to->stride);
		y = to->upside ? b->h - 1 - (int)(first + k) : (int)first + k;
		for (x = 0; x < MIN(b->w, to->w); x++)
			if (to->bpp == 32 && b->bpp == 32)
				((u32 *)one.bits)[x] = ((u32 *)(b->bits +
				    y * b->stride))[x];
			else
				put(&one, x, 0, get(b, x, y));
	}
	free(to);
	return bits != NULL ? k : b->h;
}

static W u32
GetDIBColorTable(HANDLE h, u32 first, u32 n, u32 *out)
{
	u32 i;
	DC_OF(h);

	for (i = 0; d->bm != NULL && d->bm->bpp <= 8 && i < n &&
	    first + i < 1U << d->bm->bpp; i++)
		out[i] = d->bm->pal[first + i];
	return i;
}

static W u32
SetDIBColorTable(HANDLE h, u32 first, u32 n, const u32 *in)
{
	u32 i;
	DC_OF(h);

	for (i = 0; d->bm != NULL && d->bm->bpp <= 8 && i < n &&
	    first + i < 1U << d->bm->bpp; i++)
		d->bm->pal[first + i] = in[i] & 0xffffff;
	return i;
}

static RECT
raw_rect(struct dc *d, int x, int y, int w, int h)
{
	RECT r = { x, y, x + w, y + h };

	to_device(d, (POINT *)&r, 2);
	return r;
}

static BOOL
copy_bits(HANDLE to, int x, int y, int w, int h, HANDLE from, int sx, int sy,
    int sw, int sh, u32 op, const struct blend *how)
{
	struct dc *s = NULL;
	RECT q = { 0, 0, 1, 1 };
	DC_OF(to);

	if ((op >> 18 & 0x33) != (op >> 16 & 0x33) || how != NULL) {
		if ((s = thing_of(from, G_DC)) == NULL)
			return fail(ERROR_INVALID_HANDLE);
		touch_dc(s);
		if (s->bm == NULL)
			return 1;
		q = raw_rect(s, sx, sy, sw, sh);
		shift(&q, s->ox, s->oy);
	}
	blit(d, raw_rect(d, x, y, w, h), s != NULL ? s->bm : NULL, q, op,
	    s != NULL ? s->s.back : 0, how);
	return 1;
}

/* For control.c: a picture as it is. */
void
copy_bitmap(struct dc *d, int x, int y, struct bitmap *b)
{
	if (touch_dc(d))
		blit(d, (RECT){ x, y, x + b->w, y + b->h }, b,
		    (RECT){ 0, 0, b->w, b->h }, 0xcc0020, 0, NULL);
}

static W BOOL
BitBlt(HANDLE to, int x, int y, int w, int h, HANDLE from, int sx, int sy,
    u32 op)
{ return copy_bits(to, x, y, w, h, from, sx, sy, w, h, op, NULL); }
static W BOOL
StretchBlt(HANDLE to, int x, int y, int w, int h, HANDLE from, int sx, int sy,
    int sw, int sh, u32 op)
{ return copy_bits(to, x, y, w, h, from, sx, sy, sw, sh, op, NULL); }
static W BOOL
PatBlt(HANDLE to, int x, int y, int w, int h, u32 op)
{ return copy_bits(to, x, y, w, h, NULL, 0, 0, 0, 0, op, NULL); }

static W BOOL
TransparentBlt(HANDLE to, int x, int y, int w, int h, HANDLE from, int sx,
    int sy, int sw, int sh, u32 key)
{
	struct blend b = { .key = SWAP(key) };

	return copy_bits(to, x, y, w, h, from, sx, sy, sw, sh, 0xcc0020, &b);
}

static W BOOL
AlphaBlend(HANDLE to, int x, int y, int w, int h, HANDLE from, int sx, int sy,
    int sw, int sh, u32 f)
{
	struct blend b = { 1, f >> 16 & 0xff, f >> 24 & 1, -1 };

	return copy_bits(to, x, y, w, h, from, sx, sy, sw, sh, 0xcc0020, &b);
}

/* With a mask: white is the source, black leaves what is there. */
static W BOOL
MaskBlt(HANDLE to, int x, int y, int w, int h, HANDLE from, int sx, int sy,
    HANDLE mask, int mx, int my, u32 op)
{
	struct bitmap *m;
	int i, j;
	LOCKED;

	if ((m = thing_of(mask, G_BITMAP)) == NULL)
		return BitBlt(to, x, y, w, h, from, sx, sy, op);
	for (j = 0; j < h; j++)
		for (i = 0; i < w; i++)
			if (mx + i < m->w && my + j < m->h &&
			    get(m, mx + i, my + j))
				BitBlt(to, x + i, y + j, 1, 1, from, sx + i,
				    sy + j, op);
	return 1;
}

static W int
StretchDIBits(HANDLE h, int x, int y, int w, int high, int sx, int sy, int sw,
    int sh, const void *bits, const u8 *head, u32 usage, u32 op)
{
	struct bitmap *b, *t;
	RECT q;
	DC_OF(h);

	if (bits == NULL)
		return copy_bits(h, x, y, w, high, NULL, 0, 0, 0, 0, op, NULL);
	if ((b = from_dib(head, bits, usage == 1)) == NULL)
		return 0;
	/* sy is from the lowest row of one that begins with it. */
	if (b->upside)
		sy = b->h - sy - sh;
	q = (RECT){ sx, sy, sx + sw, sy + sh };
	t = b->bpp == 32 ? NULL : unpack(b);
	blit(d, raw_rect(d, x, y, w, high), t != NULL ? t : b, q, op, 0, NULL);
	if (t != NULL)
		free_bitmap(t);
	high = b->h;
	free(b);
	return high;
}

static W int
SetDIBitsToDevice(HANDLE h, int x, int y, u32 w, u32 high, int sx, int sy,
    u32 first, u32 n, const u8 *bits, const u8 *head, u32 usage)
{
	struct bitmap *b;
	u8 own[40 + 1024];
	u32 size = FIELD(u32, head, 0), all = MIN(size + 1024, sizeof(own));
	int total = FIELD(int, head, 8);

	/* A band of it is a picture of that height. */
	if (first != 0 || (int)n != abs(total)) {
		if (size > 40)
			unsupported("SetDIBitsToDevice: a band of a V4 DIB");
		if (FIELD(u16, head, 14) > 8)
			all = size;
		memcpy(own, head, all);
		FIELD(int, own, 8) = total > 0 ? (int)n : -(int)n;
		head = own;
		y += (int)high - (int)(n + first);
		high = n;
		sy = 0;
	}
	if ((b = from_dib(head, bits, usage == 1)) == NULL)
		return 0;
	free(b);
	StretchDIBits(h, x, y, w, high, sx, sy, w, high, bits, head, usage,
	    0xcc0020);
	return n;
}

static W BOOL
GradientFill(HANDLE h, const u8 *v, u32 nv, const u32 *mesh, u32 n, u32 how)
{
	u32 i;
	int k, c;
	DC_OF(h);

	if (how > 1)
		unsupported("GradientFill: triangles");
	for (i = 0; i < n; i++, mesh += 2) {
		const u8 *a = v + mesh[0] * 16, *b = v + mesh[1] * 16, *t;
		RECT r;
		int along;

		if (FIELD(int, a, how * 4) > FIELD(int, b, how * 4))
			t = a, a = b, b = t;
		r = device_rect(d, FIELD(int, a, 0), FIELD(int, a, 4),
		    FIELD(int, b, 0), FIELD(int, b, 4));
		along = how == 0 ? r.right - r.left : r.bottom - r.top;
		for (k = 0; k < along; k++) {
			u32 color = 0;
			RECT s = r;

			for (c = 0; c < 3; c++) {
				int p = FIELD(u16, a, 8 + c * 2);
				int q = FIELD(u16, b, 8 + c * 2);

				color = color << 8 |
				    (p + (i64)(q - p) * k / along) >> 8;
			}
			if (how == 0)
				s.right = (s.left += k) + 1;
			else
				s.bottom = (s.top += k) + 1;
			fill(d, &s, color);
		}
	}
	return 1;
}

static W BOOL GdiFlush(void) { present(1); return 1; }
static W u32 GetNearestColor(HANDLE h, u32 c) { return c & 0xffffff; }
static W int GetGraphicsMode(HANDLE h) { return 1; }

static W u32
SetLayout(HANDLE h, u32 flags)
{
	struct dc *d;
	u32 old;
	LOCKED;

	if (!(d = thing_of(h, G_DC)) || (flags & ~9u))
		return fail(ERROR_INVALID_PARAMETER), ~0u;
	old = d->s.direction;
	d->s.direction = flags;
	return old;
}
static W u32
GetLayout(HANDLE h)
{
	struct dc *d;
	LOCKED;

	return (d = thing_of(h, G_DC)) ? (u32)d->s.direction : ~0u;
}

struct palette {
	struct thing t;
	u32 n;
	u32 colors[];
};

static W HANDLE
CreatePalette(const u16 *log)
{
	struct palette *pal;
	LOCKED;

	if (!log || !log[1])
		return fail(ERROR_INVALID_PARAMETER), NULL;
	pal = calloc(1, sizeof(*pal) + log[1] * 4);
	if (!pal)
		return fail(ERROR_NOT_ENOUGH_MEMORY), NULL;
	pal->n = log[1];
	memcpy(pal->colors, log + 2, pal->n * 4);
	return name_thing(pal, G_PALETTE);
}

static W u32
GetPaletteEntries(HANDLE h, u32 start, u32 n, u32 *colors)
{
	struct palette *pal;
	LOCKED;

	if (!(pal = thing_of(h, G_PALETTE)) || start >= pal->n)
		return 0;
	if (!colors)
		return pal->n;
	n = MIN(n, pal->n - start);
	memcpy(colors, pal->colors + start, n * 4);
	return n;
}

const struct export gdi32_exports[] = {
	F(SetLayout), F(GetLayout), F(CreatePalette), F(GetPaletteEntries),
	F(GetStockObject), F(CreatePen), F(CreatePenIndirect), F(ExtCreatePen),
	F(CreateSolidBrush), F(CreateHatchBrush), F(CreatePatternBrush),
	F(CreateBrushIndirect), F(CreateCompatibleDC), F(CreateDCW),
	{ "CreateDCA", CreateDCW }, { "CreateICW", CreateDCW },
	{ "CreateICA", CreateDCW }, F(DeleteDC), F(DeleteObject),
	F(SelectObject), F(GetCurrentObject), F(GetObjectType), F(GetObjectA),
	F(GetObjectW), F(SaveDC), F(RestoreDC),
	F(SetTextColor), F(GetTextColor), F(SetBkColor), F(GetBkColor),
	F(SetDCPenColor), F(GetDCPenColor), F(SetDCBrushColor),
	F(GetDCBrushColor), F(SetROP2), F(GetROP2), F(SetTextAlign),
	F(GetTextAlign), F(SetPolyFillMode), F(GetPolyFillMode),
	F(SetStretchBltMode), F(GetStretchBltMode), F(SetTextCharacterExtra),
	F(GetTextCharacterExtra), F(SetBkMode), F(GetBkMode),
	F(GetDeviceCaps), F(SetMapMode), F(GetMapMode), F(SetWindowExtEx),
	F(GetWindowExtEx), F(SetViewportExtEx), F(GetViewportExtEx),
	F(SetWindowOrgEx), F(GetWindowOrgEx), F(OffsetWindowOrgEx),
	F(SetViewportOrgEx), F(GetViewportOrgEx), F(OffsetViewportOrgEx),
	F(SetBrushOrgEx), F(GetBrushOrgEx), F(OffsetBrushOrgEx), F(LPtoDP), F(DPtoLP),
	F(CreateRectRgn), F(CreateRectRgnIndirect), F(CreateRoundRectRgn),
	F(CreateEllipticRgn), F(CreateEllipticRgnIndirect), F(CombineRgn),
	F(SetRectRgn), F(OffsetRgn), F(GetRgnBox), F(PtInRegion),
	F(RectInRegion), F(EqualRgn), F(FillRgn), F(PaintRgn), F(FrameRgn),
	F(ExtSelectClipRgn), F(SelectClipRgn), F(IntersectClipRect),
	F(ExcludeClipRect), F(GetClipBox), F(GetClipRgn), F(PtVisible),
	F(RectVisible), F(MoveToEx), F(GetCurrentPositionEx), F(LineTo),
	F(Polyline), F(PolylineTo), F(PolyPolyline), F(PolyPolygon),
	F(Polygon), F(PolyBezier), F(PolyBezierTo), F(RoundRect),
	F(Rectangle), F(Ellipse), F(Arc), F(Chord), F(Pie), F(SetPixel),
	F(SetPixelV), F(GetPixel), F(ExtFloodFill), F(FloodFill),
	F(CreateCompatibleBitmap), F(SetBitmapBits), F(GetBitmapBits),
	F(CreateBitmap), F(CreateBitmapIndirect), F(CreateDIBSection),
	F(SetDIBits), F(CreateDIBitmap), F(GetDIBits), F(GetDIBColorTable),
	F(SetDIBColorTable), F(BitBlt), F(StretchBlt), F(PatBlt), F(MaskBlt),
	F(StretchDIBits), F(SetDIBitsToDevice), F(GdiFlush),
	{ "GdiTransparentBlt", TransparentBlt },
	{ "GdiAlphaBlend", AlphaBlend }, { "GdiGradientFill", GradientFill },
	F(GetNearestColor), F(GetGraphicsMode),
	END
};
const struct export msimg32_exports[] = {
	F(TransparentBlt), F(AlphaBlend), F(GradientFill),
	END
};
