/*
 * gdi32: text.  Two families are behind all the names a program may ask for:
 * Inter for those with letters of their own width and JetBrains Mono for the
 * others, drawn by FreeType.
 */
#include "gui.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include FT_SIZES_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FONTS	"/usr/share/fonts/"
static struct face {
	const char *file;
	const wc *family;
	int fixed, bold;
	FT_Face ft;
	int tried;
} faces[] = {
	{ FONTS "inter/Inter-Regular.ttf", u"Inter", 0, 0, NULL, 0 },
	{ FONTS "inter/Inter-Bold.ttf", u"Inter", 0, 1, NULL, 0 },
	{ FONTS "jetbrains-mono/JetBrainsMono-Regular.ttf",
	    u"JetBrains Mono", 1, 0, NULL, 0 },
	{ FONTS "jetbrains-mono/JetBrainsMono-Bold.ttf",
	    u"JetBrains Mono", 1, 1, NULL, 0 },
};

/* The names of fonts whose letters are all as wide as each other. */
static const wc *const typewriters[] = { u"courier", u"courier new",
    u"consolas", u"lucida console", u"fixedsys", u"terminal",
    u"cascadia mono", u"cascadia code", u"jetbrains mono", u"monospace",
    u"dejavu sans mono", u"andale mono" };

static struct face *
open_face(int fixed, int bold)
{
	static FT_Library lib;
	struct face *f = &faces[fixed * 2 + bold];

	if (lib == NULL && FT_Init_FreeType(&lib) != 0)
		die("no memory for fonts");
	if (!f->tried) {
		f->tried = 1;
		if (FT_New_Face(lib, f->file, 0, &f->ft) != 0) {
			f->ft = NULL;
			fprintf(stderr, "winrun: no font %s\n", f->file);
		}
	}
	if (f->ft == NULL && bold)
		return open_face(fixed, 0);
	return f;
}

static int
scaled(FT_Face f, int v, int em)
{
	return (v * em + (v < 0 ? -f->units_per_EM : f->units_per_EM) / 2) /
	    f->units_per_EM;
}

/* Find the file and the size.  Without a file letters are empty boxes. */
int
use_font(struct font *f)
{
	FT_Size size;
	FT_Face ft;
	u32 i;
	int fixed = (f->lf.pitch & 3) == 1 || (f->lf.pitch >> 4) == 3;
	int h = f->lf.height;

	if (f->face != NULL)
		return f->face->ft != NULL;
	for (i = 0; i < NELEM(typewriters); i++)
		fixed |= cmpi16(f->lf.face, typewriters[i]) == 0;
	f->face = open_face(fixed, f->lf.weight >= 600);
	ft = f->face->ft;
	if (h == 0)
		h = -13;
	if (ft == NULL) {
		f->em = h < 0 ? -h : h * 4 / 5;
		f->ascent = f->em;
		f->descent = f->em / 4;
		f->average = f->widest = (f->em + 1) / 2;
		return 0;
	}
	/* Positive: of the whole line, not of the letters. */
	f->em = h < 0 ? -h : h * ft->units_per_EM /
	    (ft->ascender - ft->descender);
	if (f->em < 1)
		f->em = 1;
	if (f->em > 2000)
		f->em = 2000;
	f->ascent = scaled(ft, ft->ascender, f->em);
	f->descent = h < 0 ? scaled(ft, -ft->descender, f->em) :
	    h - f->ascent;
	f->widest = scaled(ft, ft->max_advance_width, f->em);
	if (FT_New_Size(ft, &size) != 0)
		die("no memory for fonts");
	f->size = size;
	FT_Activate_Size(size);
	FT_Set_Pixel_Sizes(ft, 0, f->em);
	f->average = glyph_of(f, 'x')->advance;
	if (f->face->fixed)
		f->widest = f->average;
	return 1;
}

static void
draw_glyph(struct font *f, struct glyph *g)
{
	FT_Face ft = f->face->ft;
	FT_Matrix slant = { 0x10000, 0x3000, 0, 0x10000 };
	FT_Bitmap *b;
	u32 n;
	int y;

	FT_Activate_Size(f->size);
	n = FT_Get_Char_Index(ft, g->c);
	if (n == 0 && g->c < ' ')
		return;
	if (FT_Load_Glyph(ft, n, FT_LOAD_TARGET_LIGHT) != 0)
		return;
	g->advance = (ft->glyph->advance.x + 32) >> 6;
	if (f->lf.italic)
		FT_Outline_Transform(&ft->glyph->outline, &slant);
	if (FT_Render_Glyph(ft->glyph, FT_RENDER_MODE_NORMAL) != 0)
		return;
	b = &ft->glyph->bitmap;
	g->left = ft->glyph->bitmap_left;
	g->top = ft->glyph->bitmap_top;
	if (b->width == 0 || b->rows == 0)
		return;
	g->w = b->width;
	g->h = b->rows;
	if ((g->cover = malloc(g->w * g->h)) == NULL)
		die("out of memory");
	for (y = 0; y < g->h; y++)
		memcpy(g->cover + y * g->w, b->buffer + y * b->pitch, g->w);
}

struct glyph *
glyph_of(struct font *f, u32 c)
{
	struct glyph *g, **where = &f->glyphs[c % NELEM(f->glyphs)];

	for (g = *where; g != NULL; g = g->next)
		if (g->c == c)
			return g;
	if ((g = calloc(1, sizeof(*g))) == NULL)
		die("out of memory");
	g->c = c;
	g->next = *where;
	*where = g;
	if (f->face->ft != NULL)
		draw_glyph(f, g);
	else
		g->advance = f->average;
	return g;
}

/* The character at s[*i], which may be two units; *i goes past it. */
static u32
next_char(const wc *s, int n, int *i)
{
	u32 c = s[(*i)++];

	if ((c & 0xfc00) == 0xd800 && *i < n && (s[*i] & 0xfc00) == 0xdc00)
		c = 0x10000 + ((c & 0x3ff) << 10) + (s[(*i)++] & 0x3ff);
	return c;
}

int
text_width(struct font *f, const wc *s, int n)
{
	int i, w = 0;

	use_font(f);
	for (i = 0; i < n; )
		w += glyph_of(f, next_char(s, n, &i))->advance;
	return w;
}

/* Lay the text over what is there; device pixels. */
static void
lay(struct dc *d, int x, int y, const wc *s, int n, const int *dx, u32 color)
{
	struct font *f = d->s.font;
	struct bitmap *bm = d->bm;
	int i, k;
	RECT box, all = { 0, 0, 0, 0 };

	y += d->oy + f->ascent;
	x += d->ox;
	for (i = 0; i < n; ) {
		int start = i;
		struct glyph *g = glyph_of(f, next_char(s, n, &i));
		RECT r = { x + g->left, y - g->top, x + g->left + g->w,
		    y - g->top + g->h };

		for (k = 0; k < d->eff.n && g->cover != NULL; k++) {
			int px, py;

			if (!cross(&box, &r, &d->eff.r[k]))
				continue;
			join(&all, &box);
			for (py = box.top; py < box.bottom; py++) {
				const u8 *a = g->cover + (py - r.top) * g->w -
				    r.left;

				for (px = box.left; px < box.right; px++)
					mix_pixel(bm, px, py, color, a[px]);
			}
		}
		if (dx != NULL)
			for (; start < i; start++)
				x += dx[start];
		else
			x += g->advance + d->s.extra;
	}
	damaged(d->win, &all);
}

/* Upper left corner at (x, y), background included if it is to be. */
void
put_text(struct dc *d, int x, int y, const wc *s, int n, const int *dx)
{
	struct font *f = d->s.font;
	int w, i;

	use_font(f);
	if (!touch_dc(d))
		return;
	if (dx != NULL)
		for (w = i = 0; i < n; i++)
			w += dx[i];
	else
		w = text_width(f, s, n) + d->s.extra * n;
	if (d->s.opaque) {
		RECT r = { x, y, x + w, y + f->ascent + f->descent };

		fill(d, &r, d->s.back);
	}
	lay(d, x, y, s, n, dx, d->s.text);
	if (f->lf.underline || f->lf.strikeout) {
		int thick = MAX(1, f->em / 14);
		RECT r = { x, y + f->ascent + 1, x + w,
		    y + f->ascent + 1 + thick };

		if (f->lf.underline)
			fill(d, &r, d->s.text);
		shift(&r, 0, -1 - f->ascent * 3 / 10);
		if (f->lf.strikeout)
			fill(d, &r, d->s.text);
	}
}

void
text_at(struct dc *d, int x, int y, const wc *s, int n)
{
	int was = d->s.opaque;

	d->s.opaque = 0;
	put_text(d, x, y, s, n, NULL);
	d->s.opaque = was;
}

void
forget_glyphs(struct font *f)
{
	struct glyph *g, *next;
	u32 i;

	for (i = 0; i < NELEM(f->glyphs); i++)
		for (g = f->glyphs[i]; g != NULL; g = next) {
			next = g->next;
			free(g->cover);
			free(g);
		}
	if (f->size != NULL)
		FT_Done_Size(f->size);
}

/* ---- DrawText ---- */

/*
 * One line from s: how much of it fits into width, where the next one begins
 * and what there is to draw, without the ampersands.
 */
struct row { const wc *next; wc *s; int n, w, under; };

static void
take_row(struct font *f, const wc *s, const wc *end, int width, u32 how,
    struct row *r)
{
	const wc *space = NULL;
	int at_space = 0, tab = f->average * 8, w = 0;

	r->n = 0;
	r->under = -1;
	r->s = malloc((end - s) * 8 * sizeof(wc) + 2);
	if (r->s == NULL)
		die("out of memory");
	while (s < end) {
		int from = r->n;

		if (!(how & DT_SINGLELINE) && (*s == '\n' || *s == '\r')) {
			s += *s == '\r' && s + 1 < end && s[1] == '\n' ? 2 : 1;
			goto out;
		}
		if (*s == '\n' || *s == '\r') {
			s++;
			continue;
		}
		if (*s == '&' && !(how & DT_NOPREFIX)) {
			if (++s == end)
				break;
			if (*s != '&')
				r->under = r->n;
		}
		if (*s == ' ' && (how & DT_WORDBREAK))
			space = s, at_space = r->n;
		if (*s == '\t' && (how & DT_EXPANDTABS)) {
			int to = (w / tab + 1) * tab, sp = MAX(1,
			    glyph_of(f, ' ')->advance);

			for (; w + sp <= to && r->n - from < 8; w += sp)
				r->s[r->n++] = ' ';
			s++;
			continue;
		}
		r->s[r->n++] = *s;
		w += glyph_of(f, *s)->advance;
		if ((how & DT_WORDBREAK) && w > width && *s != ' ' &&
		    from > 0 && space != NULL) {
			r->n = at_space;
			s = space + 1;
			goto out;
		}
		s++;
	}
out:
	r->next = s;
	r->w = text_width(f, r->s, r->n);
	if (r->under >= r->n)
		r->under = -1;
}

int
draw_text(struct dc *d, const wc *s, int n, RECT *box, u32 how)
{
	struct font *f = d->s.font;
	const wc *end;
	struct region clip = NO_REGION;
	int high, y, rows = 0, widest = 0, clipped = d->clipped;
	int was = d->s.opaque, width = box->right - box->left;

	use_font(f);
	high = f->ascent + f->descent;
	if (n < 0)
		n = len16(s);
	end = s + n;
	y = box->top;
	if ((how & DT_SINGLELINE) && (how & DT_VCENTER))
		y += (box->bottom - box->top - high + 1) / 2;
	else if ((how & DT_SINGLELINE) && (how & DT_BOTTOM))
		y = box->bottom - high;
	if (!(how & (DT_NOCLIP | DT_CALCRECT))) {
		rgn_copy(&clip, &d->clip);
		clip_dc(d, box);
	}
	do {
		struct row r;
		int x = box->left;

		take_row(f, s, end, width, how, &r);
		if ((how & (DT_END_ELLIPSIS | DT_PATH_ELLIPSIS)) &&
		    r.w > width) {
			int dots = 3 * glyph_of(f, '.')->advance;

			while (r.n > 0 && r.w + dots > width)
				r.w -= glyph_of(f, r.s[--r.n])->advance;
			r.s[r.n] = r.s[r.n + 1] = r.s[r.n + 2] = '.';
			r.n += 3;
			r.w += dots;
		}
		if (how & DT_CENTER)
			x += (width - r.w) / 2;
		else if (how & DT_RIGHT)
			x = box->right - r.w;
		if (!(how & DT_CALCRECT) && y < 32000) {
			put_text(d, x, y, r.s, r.n, NULL);
			if (r.under >= 0 && !(how & DT_HIDEPREFIX)) {
				RECT u = { x + text_width(f, r.s, r.under),
				    y + f->ascent + 1, 0,
				    y + f->ascent + 2 };

				u.right = u.left +
				    glyph_of(f, r.s[r.under])->advance;
				fill(d, &u, d->s.text);
			}
		}
		widest = MAX(widest, r.w);
		y += high;
		rows++;
		s = r.next;
		free(r.s);
	} while (s < end && !(how & DT_SINGLELINE));
	if (how & DT_CALCRECT) {
		box->right = box->left + widest;
		box->bottom = box->top + rows * high;
	} else if (!(how & DT_NOCLIP)) {
		rgn_free(&d->clip);
		d->clip = clip;
		d->clipped = clipped;
		d->stale = 1;
	}
	d->s.opaque = was;
	return rows * high;
}

/* ---- what programs call ---- */

#define DC_OF(h)	struct dc *d; LOCKED; \
			if ((d = thing_of(h, G_DC)) == NULL) \
				return fail(ERROR_INVALID_HANDLE); \
			use_font(d->s.font)

W HANDLE
CreateFontIndirectW(const LOGFONTW *lf)
{
	struct font *f = calloc(1, sizeof(*f));
	LOCKED;

	if (f == NULL)
		die("out of memory");
	f->lf = *lf;
	f->lf.face[31] = 0;
	return name_thing(f, G_FONT);
}

static W HANDLE
CreateFontIndirectA(const u8 *lf)
{
	LOGFONTW w;
	char name[33];

	memcpy(&w, lf, 28);
	memcpy(name, lf + 28, 32);
	name[32] = 0;
	memset(w.face, 0, sizeof(w.face));
	to16(name, strlen(name), w.face, 31);
	return CreateFontIndirectW(&w);
}

static W HANDLE
CreateFontIndirectExW(const LOGFONTW *lf) { return CreateFontIndirectW(lf); }

static W HANDLE
CreateFontW(int h, int w, int esc, int orient, int weight, u32 italic,
    u32 under, u32 strike, u32 charset, u32 out, u32 clip, u32 quality,
    u32 pitch, const wc *face)
{
	LOGFONTW lf = { h, w, esc, orient, weight, italic, under, strike,
	    charset, out, clip, quality, pitch, { 0 } };
	int i;

	for (i = 0; face != NULL && i < 31 && face[i]; i++)
		lf.face[i] = face[i];
	return CreateFontIndirectW(&lf);
}

static W HANDLE
CreateFontA(int h, int w, int esc, int orient, int weight, u32 italic,
    u32 under, u32 strike, u32 charset, u32 out, u32 clip, u32 quality,
    u32 pitch, const char *face)
{
	wc *n = dup16(face != NULL ? face : "");
	HANDLE f = CreateFontW(h, w, esc, orient, weight, italic, under,
	    strike, charset, out, clip, quality, pitch, n);

	free(n);
	return f;
}

struct font *
stock_font(int which)
{
	static struct font *made[3];
	int i = which == 10 || which == 11 || which == 16 ? 1 :
	    which == BIG_FONT ? 2 : 0;
	struct font **f = &made[i];

	if (*f == NULL) {
		LOGFONTW lf = { i == 2 ? -24 : -13, 0, 0, 0, i == 2 ? 700 : 400, 0, 0, 0,
		    204, 0, 0, 5, i == 1 ? 0x31 : 0x22, { 0 } };
		const wc *n = i != 1 ? u"Segoe UI" : u"Courier New";

		memcpy(lf.face, n, len16(n) * 2);
		*f = thing_of(CreateFontIndirectW(&lf), G_FONT);
		(*f)->t.stock = 1;
	}
	return *f;
}

/* Where TextOut's (x, y) is: SetTextAlign(). */
static void
place(struct dc *d, int *x, int *y, int w)
{
	struct font *f = d->s.font;

	if ((d->s.align & 6) == 6)
		*x -= w / 2;
	else if (d->s.align & 2)
		*x -= w;
	if ((d->s.align & 24) == 24)
		*y -= f->ascent;
	else if (d->s.align & 8)
		*y -= f->ascent + f->descent;
}

#define ETO_OPAQUE	2
#define ETO_CLIPPED	4
#define ETO_GLYPH_INDEX	0x10

static W BOOL
ExtTextOutW(HANDLE h, int x, int y, u32 how, const RECT *box, const wc *s,
    u32 n, const int *dx)
{
	struct region clip = NO_REGION;
	int w = 0, clipped, was;
	POINT p = { x, y };
	RECT r = { 0, 0, 0, 0 };
	u32 i;
	DC_OF(h);

	if (how & ETO_GLYPH_INDEX)
		unsupported("ExtTextOut: numbers of glyphs");
	if (d->s.align & 1)
		p = d->s.at;
	if (dx != NULL)
		for (i = 0; i < n; i++)
			w += dx[i];
	else
		w = text_width(d->s.font, s, n) + d->s.extra * n;
	to_device(d, &p, 1);
	if (box != NULL) {
		r = *box;
		to_device(d, (POINT *)&r, 2);
		if (how & ETO_OPAQUE)
			fill(d, &r, d->s.back);
	}
	x = p.x;
	y = p.y;
	place(d, &x, &y, w);
	clipped = d->clipped;
	if (box != NULL && (how & ETO_CLIPPED)) {
		rgn_copy(&clip, &d->clip);
		clip_dc(d, &r);
	}
	was = d->s.opaque;
	if (box != NULL && (how & ETO_OPAQUE))
		d->s.opaque = 0;
	if (n > 0)
		put_text(d, x, y, s, n, dx);
	d->s.opaque = was;
	if (box != NULL && (how & ETO_CLIPPED)) {
		rgn_free(&d->clip);
		d->clip = clip;
		d->clipped = clipped;
		d->stale = 1;
	}
	if (d->s.align & 1)
		d->s.at.x += w;
	return 1;
}

/* n bytes as UTF-16; the caller frees it. */
static wc *
wide(const char *s, int n, int *out)
{
	wc *w;

	if (n < 0)
		n = strlen(s);
	*out = to16(s, n, NULL, 0);
	if ((w = calloc(*out + 1, sizeof(wc))) == NULL)
		die("out of memory");
	to16(s, n, w, *out);
	return w;
}

static W BOOL
ExtTextOutA(HANDLE h, int x, int y, u32 how, const RECT *box, const char *s,
    u32 n, const int *dx)
{
	int len;
	wc *w = wide(s != NULL ? s : "", n, &len);
	BOOL ok = ExtTextOutW(h, x, y, how, box, w, len,
	    len == (int)n ? dx : NULL);

	free(w);
	return ok;
}

static W BOOL TextOutW(HANDLE h, int x, int y, const wc *s, int n)
{ return ExtTextOutW(h, x, y, 0, NULL, s, n, NULL); }
static W BOOL TextOutA(HANDLE h, int x, int y, const char *s, int n)
{ return ExtTextOutA(h, x, y, 0, NULL, s, n, NULL); }

static W BOOL
GetTextExtentPoint32W(HANDLE h, const wc *s, int n, SIZE *out)
{
	DC_OF(h);

	*out = (SIZE){ text_width(d->s.font, s, n) + d->s.extra * n,
	    d->s.font->ascent + d->s.font->descent };
	return 1;
}

static W BOOL
GetTextExtentPoint32A(HANDLE h, const char *s, int n, SIZE *out)
{
	int len;
	wc *w = wide(s, n, &len);
	BOOL ok = GetTextExtentPoint32W(h, w, len, out);

	free(w);
	return ok;
}

static W BOOL
GetTextExtentExPointW(HANDLE h, const wc *s, int n, int most, int *fits,
    int *each, SIZE *out)
{
	int i, w = 0;
	DC_OF(h);

	if (fits != NULL)
		*fits = 0;
	for (i = 0; i < n; i++) {
		w += glyph_of(d->s.font, s[i])->advance + d->s.extra;
		if (each != NULL)
			each[i] = w;
		if (fits != NULL && w <= most)
			*fits = i + 1;
	}
	*out = (SIZE){ w, d->s.font->ascent + d->s.font->descent };
	return 1;
}

static W BOOL
GetTextExtentExPointA(HANDLE h, const char *s, int n, int most, int *fits,
    int *each, SIZE *out)
{
	int len, count, k, bytes = 0;
	wc *w;
	BOOL ok;

	if (n < 0)
		return fail(ERROR_INVALID_PARAMETER);
	w = wide(s, n, &len);
	ok = GetTextExtentExPointW(h, w, len, most, &count, each, out);
	if (ok && fits)
		*fits = MIN(n, (int)to8(w, count, NULL, 0));
	if (ok && each) {
		for (k = len; k > 0 && bytes < n; k--) {
			int width = each[k-1];
			do {
				each[n - 1 - bytes++] = width;
			} while (bytes < n && ((u8)s[n-bytes] & 0xc0) == 0x80);
			if (k > 1 && w[k-1] >= 0xdc00 && w[k-1] < 0xe000)
				k--;
		}
	}
	free(w);
	return ok;
}

/* TEXTMETRICW, and the same with bytes for characters. */
static void
metrics(struct dc *d, int *m)
{
	struct font *f = d->s.font;

	m[0] = f->ascent + f->descent;
	m[1] = f->ascent;
	m[2] = f->descent;
	m[3] = MAX(0, m[0] - f->em);
	m[4] = 0;
	m[5] = f->average;
	m[6] = MIN(f->widest, 3 * f->em);
	m[7] = f->lf.weight >= 600 ? 700 : 400;
	m[8] = 0;
	m[9] = m[10] = 96;
}

static u8
pitch_of(struct font *f)
{
	/* The first bit says that the widths do vary. */
	return f->face->fixed ? 0x36 : 0x27;
}

static W BOOL
GetTextMetricsW(HANDLE h, int *m)
{
	wc *c = (wc *)(m + 11);
	u8 *b = (u8 *)(c + 4);
	DC_OF(h);

	metrics(d, m);
	c[0] = ' ';
	c[1] = 0xfffd;
	c[2] = '?';
	c[3] = ' ';
	b[0] = d->s.font->lf.italic;
	b[1] = d->s.font->lf.underline;
	b[2] = d->s.font->lf.strikeout;
	b[3] = pitch_of(d->s.font);
	b[4] = d->s.font->lf.charset;
	return 1;
}

static W BOOL
GetTextMetricsA(HANDLE h, int *m)
{
	u8 *b = (u8 *)(m + 11);
	DC_OF(h);

	metrics(d, m);
	b[0] = ' ';
	b[1] = 255;
	b[2] = '?';
	b[3] = ' ';
	b[4] = d->s.font->lf.italic;
	b[5] = d->s.font->lf.underline;
	b[6] = d->s.font->lf.strikeout;
	b[7] = pitch_of(d->s.font);
	b[8] = d->s.font->lf.charset;
	return 1;
}

static W BOOL
GetCharWidth32W(HANDLE h, u32 first, u32 last, int *w)
{
	DC_OF(h);

	for (; first <= last; first++)
		*w++ = glyph_of(d->s.font, first)->advance;
	return 1;
}

static W BOOL
GetCharABCWidthsW(HANDLE h, u32 first, u32 last, int *abc)
{
	DC_OF(h);

	for (; first <= last; first++, abc += 3) {
		struct glyph *g = glyph_of(d->s.font, first);

		abc[0] = g->left;
		abc[1] = g->w;
		abc[2] = g->advance - g->left - g->w;
	}
	return 1;
}

static W int
GetTextFaceW(HANDLE h, int n, wc *name)
{
	const wc *f;
	int i;
	DC_OF(h);

	f = d->s.font->lf.face[0] ? d->s.font->lf.face :
	    d->s.font->face->family;
	if (name == NULL)
		return len16(f) + 1;
	for (i = 0; i < n - 1 && f[i]; i++)
		name[i] = f[i];
	if (n > 0)
		name[i] = 0;
	return i;
}

static W int
GetTextFaceA(HANDLE h, int n, char *name)
{
	wc w[32];
	char *s;

	if (GetTextFaceW(h, 32, w) == 0)
		return 0;
	s = dup8(w);
	if (name != NULL)
		strlcpy(name, s, n);
	n = name != NULL ? strlen(name) : strlen(s) + 1;
	free(s);
	return n;
}

static W int
DrawTextW(HANDLE h, const wc *s, int n, RECT *r, u32 how)
{
	RECT at = *r;
	int high;
	DC_OF(h);

	to_device(d, (POINT *)&at, 2);
	high = draw_text(d, s, n, &at, how);
	if (how & DT_CALCRECT) {
		to_logical(d, (POINT *)&at, 2);
		*r = at;
	}
	return high;
}

static W int
DrawTextA(HANDLE h, const char *s, int n, RECT *r, u32 how)
{
	int len;
	wc *w = wide(s, n, &len);
	int high = DrawTextW(h, w, len, r, how);

	free(w);
	return high;
}
static W int DrawTextExW(HANDLE h, wc *s, int n, RECT *r, u32 how, void *more)
{ return DrawTextW(h, s, n, r, how); }
static W int DrawTextExA(HANDLE h, char *s, int n, RECT *r, u32 how, void *m)
{ return DrawTextA(h, s, n, r, how); }

static W i64
TabbedTextOutW(HANDLE h, int x, int y, const wc *s, int n, int tabs,
    const int *stop, int zero)
{
	int from = x, i, start, w, each;
	DC_OF(h);

	each = tabs == 1 ? stop[0] : d->s.font->average * 8;
	for (i = start = 0; i <= n; i++) {
		if (i < n && s[i] != '\t')
			continue;
		w = text_width(d->s.font, s + start, i - start);
		ExtTextOutW(h, x, y, 0, NULL, s + start, i - start, NULL);
		x += w;
		if (i < n) {
			int k;

			for (k = 0; tabs > 1 && k < tabs; k++)
				if (stop[k] > x - zero)
					break;
			x = tabs > 1 && k < tabs ? zero + stop[k] :
			    zero + ((x - zero) / each + 1) * each;
		}
		start = i + 1;
	}
	return (u32)(d->s.font->ascent + d->s.font->descent) << 16 |
	    ((x - from) & 0xffff);
}

static W i64
TabbedTextOutA(HANDLE h, int x, int y, const char *s, int n, int tabs,
    const int *stop, int zero)
{
	int len;
	wc *w = wide(s, n, &len);
	i64 size = TabbedTextOutW(h, x, y, w, len, tabs, stop, zero);

	free(w);
	return size;
}

/* ENUMLOGFONTEXW with a NEWTEXTMETRICEXW, for each of the two families. */
typedef W int (*font_proc)(const void *, const void *, u32, i64);
static W int
EnumFontFamiliesExW(HANDLE h, const LOGFONTW *want, font_proc f, i64 arg,
    u32 flags)
{
	int i, r = 1;

	if (thing_of(h, G_DC) == NULL)
		return fail(ERROR_INVALID_HANDLE);
	for (i = 0; i < 4 && r; i += 2) {
		struct { LOGFONTW lf; wc full[64], style[32], script[32]; } e;
		int tm[80];
		HANDLE font, was;

		if (want != NULL && want->face[0] &&
		    cmpi16(want->face, faces[i].family) != 0)
			continue;
		memset(&e, 0, sizeof(e));
		memset(tm, 0, sizeof(tm));
		e.lf.height = 16;
		e.lf.weight = 400;
		e.lf.pitch = faces[i].fixed ? 0x31 : 0x22;
		memcpy(e.lf.face, faces[i].family,
		    len16(faces[i].family) * 2);
		memcpy(e.full, e.lf.face, sizeof(e.lf.face));
		memcpy(e.style, u"Regular", 16);
		memcpy(e.script, u"Cyrillic", 18);
		e.lf.charset = 204;
		font = CreateFontIndirectW(&e.lf);
		was = select_thing(h, font);
		GetTextMetricsW(h, tm);
		select_thing(h, was);
		delete_thing(font);
		r = f(&e, tm, 4 /* TRUETYPE_FONTTYPE */, arg);
	}
	return r;
}

static W int EnumFontFamiliesW(HANDLE h, const wc *name, font_proc f, i64 arg)
{
	LOGFONTW lf;

	memset(&lf, 0, sizeof(lf));
	if (name != NULL)
		memcpy(lf.face, name, MIN(len16(name), 31) * 2);
	return EnumFontFamiliesExW(h, &lf, f, arg, 0);
}


const struct export font_exports[] = {
	F(CreateFontA), F(CreateFontW), F(CreateFontIndirectA),
	F(CreateFontIndirectW), F(CreateFontIndirectExW),
	F(ExtTextOutA), F(ExtTextOutW), F(TextOutA), F(TextOutW),
	F(GetTextExtentPoint32A), F(GetTextExtentPoint32W),
	{ "GetTextExtentPointA", GetTextExtentPoint32A },
	{ "GetTextExtentPointW", GetTextExtentPoint32W },
	F(GetTextExtentExPointA), F(GetTextExtentExPointW), F(GetTextMetricsA), F(GetTextMetricsW),
	F(GetCharWidth32W), { "GetCharWidth32A", GetCharWidth32W },
	{ "GetCharWidthA", GetCharWidth32W },
	{ "GetCharWidthW", GetCharWidth32W },
	F(GetCharABCWidthsW), { "GetCharABCWidthsA", GetCharABCWidthsW },
	F(GetTextFaceA), F(GetTextFaceW),
	F(DrawTextA), F(DrawTextW), F(DrawTextExA), F(DrawTextExW),
	F(TabbedTextOutA), F(TabbedTextOutW),
	F(EnumFontFamiliesExW), F(EnumFontFamiliesW),
	END
};
