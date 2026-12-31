/* Minimal flat GDI+ interface. Graphics borrow a DC, images own their
 * decoded pixels. Stream callbacks run without the window lock. */
#include "gui.h"
#include <math.h>
#include <png.h>
#include <stdlib.h>
#include <string.h>

enum { Ok, GenericError, InvalidParameter, OutOfMemory, ObjectBusy,
    InsufficientBuffer, NotImplemented, UnsupportedGdiplusVersion = 17 };
struct startup { struct startup *next; };
static struct startup *tokens;
struct graphics { HANDLE dc; int owned, smoothing, interpolation; };
struct ink { u32 argb; int width; };

static W int
GdiplusStartup(void **out, const u32 *input, void *callbacks)
{
	struct startup *t;
	LOCKED;

	if (!out || !input)
		return InvalidParameter;
	*out = NULL;
	if (input[0] != 1)
		return UnsupportedGdiplusVersion;
	if (input[4])		/* SuppressBackgroundThread requires hook callbacks */
		return NotImplemented;
	if (!(t = malloc(sizeof(*t))))
		return OutOfMemory;
	t->next = tokens;
	*out = tokens = t;
	return Ok;
}

static W void
GdiplusShutdown(void *token)
{
	struct startup *t, **p;
	LOCKED;

	for (p = &tokens; (t = *p); p = &t->next)
		if (t == token) {
			*p = t->next;
			free(t);
			return;
		}
}

static W void *GdipAlloc(u64 n) { return calloc(1, n); }
static W void GdipFree(void *p) { free(p); }

static W int
GdipCreateFromHDC(HANDLE h, struct graphics **out)
{
	LOCKED;
	if (!out || !thing_of(h, G_DC))
		return InvalidParameter;
	if (!(*out = calloc(1, sizeof(**out))))
		return OutOfMemory;
	(*out)->dc = h;
	(*out)->owned = 0;
	return Ok;
}

static W int
dispose(void *p)
{
	if (!p)
		return InvalidParameter;
	free(p);
	return Ok;
}

static W int
GdipCreatePen1(u32 argb, float width, int unit, struct ink **out)
{
	if (!out || !(width >= 0 && width <= 4096))
		return InvalidParameter;
	if (unit != 0 && unit != 2)
		return NotImplemented;
	if (!(*out = calloc(1, sizeof(**out))))
		return OutOfMemory;
	**out = (struct ink){ argb, MAX(1, (int)(width + .5)) };
	return Ok;
}

static W int
GdipCreateSolidFill(u32 argb, struct ink **out)
{
	return GdipCreatePen1(argb, 1, 2, out);
}

static W int
GdipCloneBrush(const struct ink *b, struct ink **out)
{
	return b ? GdipCreateSolidFill(b->argb, out) : InvalidParameter;
}

static W int
GdipDrawLinesI(struct graphics *g, const struct ink *pen, const POINT *pts, int n)
{
	struct dc *d;
	int i;
	LOCKED;

	if (!g || !pen || !pts || n < 2 || n > 65536 || !(d = thing_of(g->dc, G_DC)))
		return InvalidParameter;
	if (pen->argb >> 24 != 255)
		return NotImplemented;
	for (i = 0; i < n; i++)
		if (pts[i].x < -65536 || pts[i].x > 65536 ||
		    pts[i].y < -65536 || pts[i].y > 65536)
			return InvalidParameter;
	paint_path(d, pts, n, pen->argb, pen->width, 0);
	return Ok;
}

static W int
GdipDrawLineI(struct graphics *g, const struct ink *p, int x, int y, int a, int b)
{
	POINT pts[] = { { x, y }, { a, b } };
	return GdipDrawLinesI(g, p, pts, 2);
}

static W int
GdipFillRectangleI(struct graphics *g, const struct ink *b, int x, int y, int w, int h)
{
	struct dc *d;
	LOCKED;

	if (!g || !b || !(d = thing_of(g->dc, G_DC)) || w < 0 || h < 0 ||
	    x < -65536 || y < -65536 || (i64)x + w > 65536 || (i64)y + h > 65536)
		return InvalidParameter;
	if (b->argb >> 24 != 255)
		return NotImplemented;
	fill(d, &(RECT){ x, y, x+w, y+h }, b->argb);
	return Ok;
}

typedef W u32 (*read_method)(void *, void *, u32, u32 *);
static W int
GdipCreateBitmapFromStream(void *stream, struct bitmap **out)
{
	png_image png = { .version = PNG_IMAGE_VERSION };
	u8 *bytes = NULL, *p;
	u32 n = 0, got, hr, room = 0;
	struct bitmap *b;
	int status = GenericError;

	if (!out || !stream)
		return InvalidParameter;
	*out = NULL;
	for (;;) {
		if (room == n) {
			if (room >= 32 * 1024 * 1024)
				goto done;
			room = room ? room * 2 : 8192;
			if (!(p = realloc(bytes, room))) {
				status = OutOfMemory;
				goto done;
			}
			bytes = p;
		}
		got = 0;
		hr = (*(read_method **)stream)[3](stream, bytes + n, room - n, &got);
		if ((hr >> 31) || got > room - n)
			goto done;
		n += got;
		if (!got || hr == 1)
			break;
	}
	if (!n || !png_image_begin_read_from_memory(&png, bytes, n) ||
	    png.width > 4096 || png.height > 4096)
		goto done;
	png.format = PNG_FORMAT_BGRA;
	if (!(b = new_bitmap(png.width, png.height, 32)))
		status = OutOfMemory;
	else if (!png_image_finish_read(&png, NULL, b->bits, 0, NULL))
		free_bitmap(b);
	else {
		*out = b;
		status = Ok;
	}
done:
	png_image_free(&png);
	free(bytes);
	return status;
}

static W int
GdipDisposeImage(struct bitmap *b)
{
	if (!b)
		return InvalidParameter;
	free_bitmap(b);
	return Ok;
}

static W int GdipGetImageWidth(struct bitmap *b, u32 *w)
{ return b && w ? (*w = b->w, Ok) : InvalidParameter; }
static W int GdipGetImageHeight(struct bitmap *b, u32 *h)
{ return b && h ? (*h = b->h, Ok) : InvalidParameter; }
static W int GdipGetImagePixelFormat(struct bitmap *b, u32 *f)
{ return b && f ? (*f = 0x26200a, Ok) : InvalidParameter; }

static W int
GdipDrawImageRectRectI(struct graphics *g, struct bitmap *b, int x, int y,
    int w, int h, int sx, int sy, int sw, int sh, int unit, void *attrs,
    void *abortfn, void *arg)
{
	struct dc *d;
	RECT r, q;
	int i, u, v, bx, by;
	u32 c;
	LOCKED;

	if (!g || !b || !(d = thing_of(g->dc, G_DC)) || w < 1 || h < 1 ||
	    x < -65536 || y < -65536 || (i64)x + w > 65536 || (i64)y + h > 65536 ||
	    sw < 1 || sh < 1 || sx < 0 || sy < 0 || sx > b->w-sw || sy > b->h-sh)
		return InvalidParameter;
	if (attrs || abortfn || unit != 2)
		return NotImplemented;
	if (!touch_dc(d))
		return Ok;
	r = (RECT){ x, y, x+w, y+h };
	shift(&r, d->ox, d->oy);
	for (i = 0; i < d->eff.n; i++) {
		if (!cross(&q, &r, &d->eff.r[i]))
			continue;
		for (v = q.top; v < q.bottom; v++) {
			by = sy + (v - r.top) * sh / h;
			for (u = q.left; u < q.right; u++) {
				bx = sx + (u - r.left) * sw / w;
				c = FIELD(u32, b->bits, by * b->stride + bx * 4);
				mix_pixel(d->bm, u, v, c & 0xffffff, c >> 24);
			}
		}
		damaged(d->win, &q);
	}
	return Ok;
}

static W int
GdipDrawImageRectI(struct graphics *g, struct bitmap *b, int x, int y, int w, int h)
{
	return b ? GdipDrawImageRectRectI(g, b, x, y, w, h, 0, 0, b->w, b->h,
	    2, NULL, NULL, NULL) : InvalidParameter;
}

static W int
GdipDrawImageI(struct graphics *g, struct bitmap *b, int x, int y)
{
	return b ? GdipDrawImageRectI(g, b, x, y, b->w, b->h) : InvalidParameter;
}

/* Bitmap inputs are converted to straight-alpha BGRA. */
static W int
GdipCreateBitmapFromScan0(int w, int h, int stride, int format, const u8 *data,
    struct bitmap **out)
{
	struct bitmap *b;
	int x, y, step = (format >> 8 & 255) / 8;

	if (!out || w < 1 || h < 1 || w > 8192 || h > 8192)
		return InvalidParameter;
	if (format != 0x26200a && format != 0x22009 && format != 0x21808 &&
	    format != 0xe200b)
		return NotImplemented;
	if (data && ((stride & 3) || (stride > -w*step && stride < w*step)))
		return InvalidParameter;
	if (!(b = new_bitmap(w, h, 32)))
		return OutOfMemory;
	if (data || format == 0x21808 || format == 0x22009)
		for (y = 0; y < h; y++)
			for (x = 0; x < w; x++) {
				const u8 *p = data ? data + (i64)y*stride + x*step : NULL;
				u32 c = p ? p[0] | p[1]<<8 | p[2]<<16 : 0;
				u32 a = format & 0x40000 ? p[3] : 255;
				if (format == 0xe200b && a)
					c = MIN(255, p[0]*255/a) |
					    MIN(255, p[1]*255/a)<<8 | MIN(255, p[2]*255/a)<<16;
				FIELD(u32, b->bits, y*b->stride + x*4) = c | a<<24;
			}
	*out = b;
	return Ok;
}

static W int
GdipGetImageGraphicsContext(struct bitmap *b, struct graphics **out)
{
	struct dc *d;
	LOCKED;

	if (!b || !out)
		return InvalidParameter;
	if (!(*out = calloc(1, sizeof(**out))))
		return OutOfMemory;
	d = new_dc();
	d->bm = b;
	(*out)->dc = d->t.h;
	(*out)->owned = 1;
	return Ok;
}

static W int
GdipDeleteGraphics(struct graphics *g)
{
	struct dc *d;
	LOCKED;

	if (!g)
		return InvalidParameter;
	if (g->owned && (d = thing_of(g->dc, G_DC)))
		free_dc(d);
	free(g);
	return Ok;
}

static W int
GdipCreateHBITMAPFromBitmap(struct bitmap *b, HANDLE *out, u32 background)
{
	struct bitmap *copy;
	int x, y;
	LOCKED;

	if (!b || !out)
		return InvalidParameter;
	if (!(copy = new_bitmap(b->w, b->h, 32)))
		return OutOfMemory;
	for (y = 0; y < b->h; y++)
		for (x = 0; x < b->w; x++) {
			u32 c = FIELD(u32, b->bits, y*b->stride + x*4);
			FIELD(u32, copy->bits, y*copy->stride + x*4) = background;
			mix_pixel(copy, x, y, c & 0xffffff, c >> 24);
		}
	*out = name_thing(copy, G_BITMAP);
	return Ok;
}

static W int
GdipCreateBitmapFromHBITMAP(HANDLE h, HANDLE palette, struct bitmap **out)
{
	struct bitmap *b, *copy;
	int x, y;
	LOCKED;

	if (!out || !(b = thing_of(h, G_BITMAP)))
		return InvalidParameter;
	if (palette)
		return NotImplemented;
	if (!(copy = new_bitmap(b->w, b->h, 32)))
		return OutOfMemory;
	for (y = 0; y < b->h; y++)
		for (x = 0; x < b->w; x++)
			FIELD(u32, copy->bits, y*copy->stride + x*4) =
			    0xff000000 | pixel_of(b, x, y);
	*out = copy;
	return Ok;
}

/* One contiguous figure. Approximate an ellipse by chords no more than
 * five degrees apart, in screen coordinates (positive y points down). */
struct path {
	POINT *pts;
	int n, room, winding, closed;
};

static int
append(struct path *p, double x, double y)
{
	POINT *q;

	if (!p || !(x >= -65536 && x <= 65536 && y >= -65536 && y <= 65536))
		return InvalidParameter;
	if (p->closed)
		return NotImplemented;
	if (p->n == p->room) {
		int room = p->room ? p->room * 2 : 32;
		if (room > 65536 || !(q = realloc(p->pts, room * sizeof(*q))))
			return OutOfMemory;
		p->room = room;
		p->pts = q;
	}
	p->pts[p->n++] = (POINT){ lround(x), lround(y) };
	return Ok;
}

static W int
GdipCreatePath(int mode, struct path **out)
{
	if (!out || (mode != 0 && mode != 1))
		return InvalidParameter;
	if (!(*out = calloc(1, sizeof(**out))))
		return OutOfMemory;
	(*out)->winding = mode;
	return Ok;
}

static W int
GdipDeletePath(struct path *p)
{
	if (!p)
		return InvalidParameter;
	free(p->pts);
	free(p);
	return Ok;
}

static W int
GdipStartPathFigure(struct path *p)
{
	if (!p)
		return InvalidParameter;
	if (p->n)
		return NotImplemented;
	p->closed = 0;
	return Ok;
}

static W int
GdipClosePathFigure(struct path *p)
{
	int status;

	if (!p)
		return InvalidParameter;
	if (p->n && !p->closed) {
		status = append(p, p->pts[0].x, p->pts[0].y);
		if (status)
			return status;
		p->closed = 1;
	}
	return Ok;
}

static W int
GdipAddPathLineI(struct path *p, int x, int y, int a, int b)
{
	int status = append(p, x, y);
	return status ? status : append(p, a, b);
}

static W int
GdipAddPathArcI(struct path *p, int x, int y, int w, int h, float start, float sweep)
{
	int i, n, status;
	double a, rx = w * .5, ry = h * .5;

	if (!p || w <= 0 || h <= 0 || !isfinite(start) || !isfinite(sweep))
		return InvalidParameter;
	sweep = MAX(-360, MIN(360, sweep));
	n = 1 + (int)(fabs(sweep) / 5);
	for (i = 0; i <= n; i++) {
		a = (start + sweep * (double)i / n) * 0.017453292519943295;
		status = append(p, x + rx * (1 + cos(a)), y + ry * (1 + sin(a)));
		if (status)
			return status;
	}
	return Ok;
}

static W int
GdipAddPathBezierI(struct path *p, int x, int y, int a, int b, int c,
    int d, int ex, int ey)
{
	int i, status;
	for (i = 0; i <= 32; i++) {
		double t = i / 32., u = 1 - t;
		status = append(p, u*u*u*x + 3*u*u*t*a + 3*u*t*t*c + t*t*t*ex,
		    u*u*u*y + 3*u*u*t*b + 3*u*t*t*d + t*t*t*ey);
		if (status)
			return status;
	}
	return Ok;
}

static W int
GdipDrawPath(struct graphics *g, struct ink *pen, struct path *p)
{
	return p ? GdipDrawLinesI(g, pen, p->pts, p->n) : InvalidParameter;
}

static W int
GdipFillPath(struct graphics *g, struct ink *brush, struct path *p)
{
	struct dc *d;
	LOCKED;

	if (!g || !brush || !p || p->n < 3 || !(d = thing_of(g->dc, G_DC)))
		return InvalidParameter;
	if (brush->argb >> 24 != 255)
		return NotImplemented;
	paint_path(d, p->pts, p->n, brush->argb, 0, p->winding);
	return Ok;
}

static W int
GdipDrawBezierI(struct graphics *g, struct ink *pen, int x, int y, int a,
    int b, int c, int d, int ex, int ey)
{
	struct path p = { 0 };
	int status = GdipAddPathBezierI(&p, x, y, a, b, c, d, ex, ey);

	if (!status)
		status = GdipDrawPath(g, pen, &p);
	free(p.pts);
	return status;
}

static W int
GdipDrawArcI(struct graphics *g, struct ink *pen, int x, int y, int w, int h,
    float start, float sweep)
{
	struct path p = { 0 };
	int status = GdipAddPathArcI(&p, x, y, w, h, start, sweep);

	if (!status)
		status = GdipDrawPath(g, pen, &p);
	free(p.pts);
	return status;
}

static W int
GdipSetSmoothingMode(struct graphics *g, int mode)
{
	if (!g || mode < 0 || mode > 6)
		return InvalidParameter;
	/* Only aliased geometry (default, high speed, none) is available. */
	if (mode != 0 && mode != 1 && mode != 3)
		return NotImplemented;
	g->smoothing = mode;
	return Ok;
}

static W int
GdipSetInterpolationMode(struct graphics *g, int mode)
{
	if (!g || mode < 0 || mode > 7)
		return InvalidParameter;
	if (mode != 5)
		return NotImplemented;
	g->interpolation = mode;
	return Ok;
}

const struct export plus_exports[] = {
	F(GdipSetSmoothingMode), F(GdipSetInterpolationMode),
	F(GdipCreatePath), F(GdipDeletePath), F(GdipStartPathFigure),
	F(GdipClosePathFigure), F(GdipAddPathLineI), F(GdipAddPathArcI),
	F(GdipAddPathBezierI), F(GdipDrawBezierI), F(GdipDrawArcI),
	F(GdipDrawPath), F(GdipFillPath),
	F(GdipCreateBitmapFromScan0), F(GdipGetImageGraphicsContext),
	F(GdipCreateHBITMAPFromBitmap), F(GdipCreateBitmapFromHBITMAP),
	F(GdiplusStartup), F(GdiplusShutdown), F(GdipAlloc), F(GdipFree),
	F(GdipCreateFromHDC), F(GdipDeleteGraphics),
	F(GdipCreateSolidFill), F(GdipCloneBrush), { "GdipDeleteBrush", dispose },
	F(GdipCreatePen1), { "GdipDeletePen", dispose },
	F(GdipDrawLineI), F(GdipDrawLinesI), F(GdipFillRectangleI),
	F(GdipCreateBitmapFromStream), F(GdipDisposeImage),
	F(GdipGetImageWidth), F(GdipGetImageHeight), F(GdipGetImagePixelFormat),
	F(GdipDrawImageRectRectI), F(GdipDrawImageRectI), F(GdipDrawImageI), END
};
