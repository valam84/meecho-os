/* RT_GROUP_ICON selects an RT_ICON, a bottom-up colour DIB followed by
 * a one-bit AND mask. Keep the original samples for scaled drawing. */
#include "gui.h"
#include <stdlib.h>
#include <png.h>
#include <string.h>

struct icon {
	struct thing t;
	int w, h, cx, cy, alpha, cursor, hotx, hoty;
	u32 *pixels;
	u8 *mask;
	HANDLE module;
	const u8 *source;
};

static struct icon *
new_icon(int w, int h)
{
	struct icon *i = calloc(1, sizeof(*i));

	if (!i || !(i->pixels = calloc(w * h, sizeof(u32))) ||
	    !(i->mask = calloc(w * h, 1)))
		die("out of memory");
	i->w = i->cx = w;
	i->h = i->cy = h;
	name_thing(i, G_ICON);
	return i;
}

static HANDLE
png_icon(const u8 *data, u32 size, HANDLE module, int cx, int cy, u32 flags)
{
	png_image image = { .version = PNG_IMAGE_VERSION };
	struct icon *i;
	u32 *pixels, k;

	if (!png_image_begin_read_from_memory(&image, data, size))
		return NULL;
	image.format = PNG_FORMAT_BGRA;
	if (image.width > 4096 || image.height > 4096 ||
	    !(pixels = malloc(PNG_IMAGE_SIZE(image)))) {
		png_image_free(&image);
		return NULL;
	}
	if (!png_image_finish_read(&image, NULL, pixels, 0, NULL)) {
		png_image_free(&image);
		free(pixels);
		return NULL;
	}
	i = new_icon(image.width, image.height);
	png_image_free(&image);
	free(i->pixels);
	i->pixels = pixels;
	i->alpha = 1;
	i->t.stock = !!(flags & 0x8000);
	i->module = module;
	i->source = data;
	i->cx = cx ? cx : i->w;
	i->cy = cy ? cy : i->h;
	for (k = 0; k < (u32)(i->w * i->h); k++)
		i->mask[k] = !(pixels[k] >> 24);
	return i->t.h;
}

struct icon_info {
	int icon;
	u32 x, y;
	HANDLE mask, color;
};

static W HANDLE
CreateIconIndirect(const struct icon_info *info)
{
	struct bitmap *c, *m;
	struct icon *i;
	int w, h, x, y;
	LOCKED;

	if (!info)
		return fail(ERROR_INVALID_PARAMETER), NULL;
	m = thing_of(info->mask, G_BITMAP);
	c = thing_of(info->color, G_BITMAP);
	if (!m || (info->color && !c))
		return fail(ERROR_INVALID_HANDLE), NULL;
	w = m->w;
	h = c ? m->h : m->h / 2;
	if (!h || w > 4096 || h > 4096 || (c && (w != c->w || h != c->h)))
		return fail(ERROR_INVALID_PARAMETER), NULL;
	if (!info->icon && (info->x >= (u32)w || info->y >= (u32)h))
		return fail(ERROR_INVALID_PARAMETER), NULL;
	i = new_icon(w, h);
	i->cursor = !info->icon;
	i->hotx = info->x;
	i->hoty = info->y;
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++) {
			int k = y * w + x;
			u32 v = c ? pixel_of(c, x, y) : pixel_of(m, x, y + h);

			if (c && c->bpp == 32) {
				v = FIELD(u32, c->bits, c->stride * y + x * 4);
				if (v >> 24)
					i->alpha = 1;
			}
			i->pixels[k] = v;
			i->mask[k] = !!pixel_of(m, x, y);
		}
	return i->t.h;
}

static W BOOL
GetIconInfo(HANDLE h, struct icon_info *info)
{
	struct icon *i;
	struct bitmap *m, *c;
	int x, y;
	LOCKED;

	if (!info || !(i = thing_of(h, G_ICON)))
		return fail(ERROR_INVALID_HANDLE);
	m = new_bitmap(i->cx, i->cy, 1);
	c = new_bitmap(i->cx, i->cy, 32);
	if (!m || !c) {
		if (m)
			free_bitmap(m);
		if (c)
			free_bitmap(c);
		return fail(ERROR_NOT_ENOUGH_MEMORY);
	}
	for (y = 0; y < c->h; y++)
		for (x = 0; x < c->w; x++) {
			int k = y * i->h / c->h * i->w + x * i->w / c->w;

			mix_pixel(m, x, y, i->mask[k] ? 0xffffff : 0, 255);
			FIELD(u32, c->bits, c->stride * y + x * 4) = i->pixels[k];
		}
	*info = (struct icon_info){ !i->cursor,
	    i->cursor ? i->hotx : c->w / 2, i->cursor ? i->hoty : c->h / 2,
	    name_thing(m, G_BITMAP), name_thing(c, G_BITMAP) };
	return 1;
}

static W HANDLE
CopyIcon(HANDLE h)
{
	struct icon *i, *copy;
	LOCKED;

	if (!(i = thing_of(h, G_ICON)))
		return fail(ERROR_INVALID_HANDLE), NULL;
	copy = new_icon(i->w, i->h);
	memcpy(copy->pixels, i->pixels, i->w * i->h * 4);
	memcpy(copy->mask, i->mask, i->w * i->h);
	copy->alpha = i->alpha;
	copy->cursor = i->cursor;
	copy->hotx = i->hotx;
	copy->hoty = i->hoty;
	copy->cx = i->cx;
	copy->cy = i->cy;
	return copy->t.h;
}

static HANDLE
application(void)
{
	static struct icon *app;
	int x, y;

	if (!app) {
		app = new_icon(32, 32);
		app->t.stock = 1;
		for (y = 0; y < 32; y++)
			for (x = 0; x < 32; x++) {
				int k = y * 32 + x;
				if (x < 2 || x > 29 || y < 4 || y > 27)
					app->mask[k] = 1;
				else
					app->pixels[k] = x < 4 || x > 27 ||
					    y < 10 || y > 25 ? 0x3375ab : 0xffffff;
			}
	}
	return app->t.h;
}

static HANDLE
load_image(HANDLE m, const wc *name, int cx, int cy, u32 flags, int cursor)
{
	const u8 *group, *p = NULL, *bits, *mask;
	u32 size, index = 0, colours = 0;
	int best = 0x7fffffff, n, k, w, h, bpp, stride, pitch, x, y;
	struct icon *i;
	int hx = 0, hy = 0;
	LOCKED;

	if (!cursor && !m && (u64)name == 32512)
		return application();
	if (cx < 0 || cy < 0 || cx > 32767 || cy > 32767)
		return NULL;
	if (flags & 0x40) {	/* LR_DEFAULTSIZE */
		if (!cx)
			cx = 32;
		if (!cy)
			cy = 32;
	}
	group = find_resource(m, cursor ? (wc *)12 : (wc *)14, name, &size);
	if (!group || size < 6 || FIELD(u16, group, 2) != 1 + cursor)
		return fail(1814), NULL;
	n = FIELD(u16, group, 4);
	if (n < 1 || size < 6U + 14U * n)
		return NULL;
	for (k = 0; k < n; k++) {
		const u8 *e = group + 6 + 14 * k;
		int ew = cursor ? FIELD(u16, e, 0) : (e[0] ? e[0] : 256);
		int eh = cursor ? FIELD(u16, e, 2) / 2 : (e[1] ? e[1] : 256);
		int distance = (cx ? abs(cx - ew) : 0) + (cy ? abs(cy - eh) : 0);
		if (distance < best || (distance == best &&
		    FIELD(u16, e, 6) > FIELD(u16, p, 6))) {
			best = distance;
			p = e;
		}
	}
	p = find_resource(m, cursor ? (wc *)1 : (wc *)3,
	    (wc *)(u64)FIELD(u16, p, 12), &size);
	if (cursor && p && size >= 4) {
		hx = FIELD(u16, p, 0);
		hy = FIELD(u16, p, 2);
		p += 4;
		size -= 4;
	}
	if (!p || size < 40)
		return NULL;
	if (flags & 0x8000)
		while ((i = next_thing(G_ICON, &index)) != NULL)
			if (i->t.stock && i->module == m && i->source == p &&
			    i->cursor == cursor)
				return i->t.h;
	if (!png_sig_cmp(p, 0, 8)) {
		HANDLE hpng = png_icon(p, size, m, cx, cy, flags);
		if (!hpng)
			return NULL;
		i = thing_of(hpng, G_ICON);
		goto loaded;
	}
	w = FIELD(int, p, 4);
	h = FIELD(int, p, 8) / 2;
	bpp = FIELD(u16, p, 14);
	if (FIELD(u32, p, 0) != 40 || (bpp != 1 && bpp != 4 &&
	    bpp != 8 && bpp != 24 && bpp != 32) ||
	    FIELD(u32, p, 16) != 0)
		unsupported("LoadImage: unsupported icon DIB");
	if (w < 1 || h < 1 || w > 4096 || h > 4096)
		return NULL;
	stride = (w * bpp + 31) / 32 * 4;
	pitch = (w + 31) / 32 * 4;
	if (bpp <= 8) {
		colours = FIELD(u32, p, 32);
		if (!colours)
			colours = 1u << bpp;
		if (colours > (1u << bpp))
			return NULL;
	}
	if (40U + 4 * colours + (stride + pitch) * h > size)
		return NULL;
	bits = p + 40 + 4 * colours;
	mask = bits + stride * h;
	i = new_icon(w, h);
	i->t.stock = !!(flags & 0x8000);
	i->module = m;
	i->source = p;
	i->cx = cx ? cx : w;
	i->cy = cy ? cy : h;
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++) {
			const u8 *b = bits + y * stride + x * (bpp / 8);
			if (colours) {
				int bit = x * bpp;
				u32 sample = bits[y * stride + bit / 8];
				sample >>= 8 - bpp - (bit & 7);
				sample &= (1u << bpp) - 1;
				if (sample >= colours) {
					forget_thing(i);
					free(i->mask);
					free(i->pixels);
					free(i);
					return NULL;
				}
				b = p + 40 + 4 * sample;
			}
			k = (h - 1 - y) * w + x;
			i->pixels[k] = b[0] | b[1] << 8 | b[2] << 16;
			if (bpp == 32 && b[3]) {
				i->alpha = 1;
				i->pixels[k] |= (u32)b[3] << 24;
			}
			i->mask[k] = mask[y * pitch + x / 8] & (128 >> (x & 7));
		}
loaded:
	i->cursor = cursor;
	i->hotx = MIN(i->cx - 1, hx * i->cx / i->w);
	i->hoty = MIN(i->cy - 1, hy * i->cy / i->h);
	return i->t.h;
}

HANDLE
load_icon(HANDLE m, const wc *name, int cx, int cy, u32 flags)
{
	return load_image(m, name, cx, cy, flags, 0);
}

HANDLE
load_cursor(HANDLE m, const wc *name, int cx, int cy, u32 flags)
{
	if (!m)
		return LoadCursorW(NULL, name);
	return load_image(m, name, cx, cy, flags, 1);
}

/* Compose only into the outgoing copy. GDI and GetPixel never see this. */
int
cursor_rect(HANDLE handle, POINT at, RECT *r)
{
	struct icon *i = thing_of(handle, G_ICON);

	if (!i || !i->cursor)
		return 0;
	r->left = at.x - i->hotx;
	r->top = at.y - i->hoty;
	r->right = r->left + i->cx;
	r->bottom = r->top + i->cy;
	return 1;
}

void
paint_cursor(HANDLE handle, const RECT *r, u32 *dst, int w, int h)
{
	struct icon *i = thing_of(handle, G_ICON);
	int x, y, shift;

	if (!i || !i->cursor)
		return;
	for (y = MAX(r->top, 0); y < MIN(r->bottom, h); y++)
		for (x = MAX(r->left, 0); x < MIN(r->right, w); x++) {
			int k = (y - r->top) * i->h / i->cy * i->w +
			    (x - r->left) * i->w / i->cx;
			u32 *d = dst + (size_t)y * w + x, v = i->pixels[k];
			u32 a = v >> 24, rgb = 0;

			if (!i->alpha) {
				*d = (i->mask[k] ? *d : 0) ^ v;
				continue;
			}
			for (shift = 0; shift < 24; shift += 8)
				rgb |= ((((v >> shift) & 255) * a +
				    ((*d >> shift) & 255) * (255 - a) +
				    127) / 255) << shift;
			*d = rgb;
		}
}

static W HANDLE LoadIconW(HANDLE m, const wc *name)
{ return load_icon(m, name, 32, 32, 0x8000); }

static W HANDLE
LoadIconA(HANDLE m, const char *name)
{
	wc *n = resource_wide(name);
	HANDLE h = LoadIconW(m, n);
	resource_drop(n);
	return h;
}

W BOOL
DestroyIcon(HANDLE h)
{
	struct icon *i;
	LOCKED;

	if (!(i = thing_of(h, G_ICON)))
		return 0;
	if (!i->t.stock) {
		forget_thing(i);
		free(i->pixels);
		free(i->mask);
		free(i);
	}
	return 1;
}

W BOOL
DrawIconEx(HANDLE dc, int x, int y, HANDLE h, int cx, int cy, u32 step,
    HANDLE back, u32 how)
{
	POINT pt = { x, y };
	struct icon *i;
	struct dc *d;
	RECT r, q;
	int j, u, v;
	LOCKED;

	i = thing_of(h, G_ICON);
	d = thing_of(dc, G_DC);
	if (!i || !d || !touch_dc(d) || !(how & 3))
		return 0;
	to_device(d, &pt, 1);
	if (!cx)
		cx = how & 8 ? 32 : i->cx;
	if (!cy)
		cy = how & 8 ? 32 : i->cy;
	if (cx <= 0 || cy <= 0 || cx > 32767 || cy > 32767)
		return 0;
	r = (RECT){ pt.x, pt.y, pt.x + cx, pt.y + cy };
	if (back && brush_of(back))
		fill_brush(d, &r, brush_of(back));
	shift(&r, d->ox, d->oy);
	for (j = 0; j < d->eff.n; j++) {
		if (!cross(&q, &r, &d->eff.r[j]))
			continue;
		for (v = q.top; v < q.bottom; v++)
			for (u = q.left; u < q.right; u++) {
				int k = (v - r.top) * i->h / cy * i->w +
				    (u - r.left) * i->w / cx;
				u32 c = i->pixels[k] & 0xffffff;
				int a = 255;
				if ((how & 3) == 1)
					c = i->mask[k] ? 0xffffff : 0;
				else if (i->alpha)
					a = i->pixels[k] >> 24;
				else if ((how & 3) == 3 && i->mask[k])
					c ^= pixel_of(d->bm, u, v);
				mix_pixel(d->bm, u, v, c, a);
			}
		damaged(d->win, &q);
	}
	return 1;
}

static W BOOL DrawIcon(HANDLE dc, int x, int y, HANDLE h)
{ return DrawIconEx(dc, x, y, h, 32, 32, 0, NULL, 3); }

const struct export icon_exports[] = {
	F(CreateIconIndirect), F(GetIconInfo), F(CopyIcon),
	F(LoadIconW), F(LoadIconA), F(DestroyIcon), F(DrawIcon), F(DrawIconEx),
	END
};
