/* A list owns its bitmaps. Keep images separate so a handle returned in
 * IMAGEINFO remains usable when the list grows. */
#include "gui.h"
#include <stdlib.h>
#include <string.h>

struct pair { HANDLE color, mask; };
struct images {
	struct thing t;
	struct pair *v;
	int count, capacity, w, h;
	u32 flags, back;
};

static struct images *
list_of(HANDLE h)
{
	return thing_of(h, G_IMAGES);
}

W HANDLE
ImageList_Create(int w, int h, u32 flags, int initial, int grow)
{
	struct images *l;
	LOCKED;

	if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || initial < 0)
		return NULL;
	if (!(l = calloc(1, sizeof(*l))))
		return NULL;
	l->w = w;
	l->h = h;
	l->flags = flags;
	l->back = ~0u;
	return name_thing(l, G_IMAGES);
}

static void
release(struct pair p)
{
	delete_thing(p.color);
	if (p.mask)
		delete_thing(p.mask);
}

static W BOOL
ImageList_Remove(HANDLE h, int i)
{
	struct images *l;
	LOCKED;

	if (!(l = list_of(h)) || i < -1 || i >= l->count)
		return 0;
	if (i < 0) {
		while (l->count)
			release(l->v[--l->count]);
	} else {
		release(l->v[i]);
		l->count--;
		memmove(l->v + i, l->v + i + 1, (l->count - i) * sizeof(*l->v));
	}
	return 1;
}

static W BOOL
ImageList_Destroy(HANDLE h)
{
	struct images *l;
	LOCKED;

	if (!(l = list_of(h)))
		return 0;
	ImageList_Remove(h, -1);
	forget_thing(l);
	free(l->v);
	free(l);
	return 1;
}

static W int
ImageList_GetImageCount(HANDLE h)
{
	struct images *l;
	LOCKED;

	return (l = list_of(h)) ? l->count : 0;
}

static W BOOL
ImageList_GetImageInfo(HANDLE h, int index, u8 *out)
{
	struct images *l;
	LOCKED;

	if (!out || !(l = list_of(h)) || index < 0 || index >= l->count)
		return 0;
	memcpy(out, &l->v[index], 16);
	memset(out + 16, 0, 8);
	FIELD(RECT, out, 24) = ((RECT){ 0, 0, l->w, l->h });
	return 1;
}

static W u32
ImageList_SetBkColor(HANDLE h, u32 color)
{
	struct images *l;
	u32 old;
	LOCKED;

	if (!(l = list_of(h)))
		return ~0u;
	old = l->back;
	l->back = color;
	return old;
}

static W BOOL
ImageList_SetIconSize(HANDLE h, int x, int y)
{
	struct images *l;
	LOCKED;

	if (!(l = list_of(h)) || x <= 0 || y <= 0 || x > 4096 || y > 4096)
		return 0;
	ImageList_Remove(h, -1);
	l->w = x;
	l->h = y;
	return 1;
}

static int
store(HANDLE h, int at, HANDLE bm, HANDLE mask, int keyed, u32 key, int strip)
{
	struct images *l;
	struct bitmap *src, *alpha, *b, *m;
	int count, width, first, i, x, y;
	LOCKED;

	l = list_of(h);
	src = thing_of(bm, G_BITMAP);
	alpha = thing_of(mask, G_BITMAP);
	if (!l || !src || (mask && !alpha) || at < -1 || at >= l->count)
		return -1;
	width = strip ? l->w : src->w;
	count = src->w / width;
	if (!count || (alpha && (alpha->w < width * count || alpha->h < src->h)))
		return -1;
	if (key == 0xff000000)
		key = pixel_of(src, 0, 0);
	else
		key = (key & 255) << 16 | (key & 0xff00) | (key >> 16 & 255);
	first = at == -1 ? l->count : at;
	for (i = 0; i < count; i++) {
		b = new_bitmap(l->w, l->h, 32);
		m = l->flags & 1 ? new_bitmap(l->w, l->h, 1) : NULL;
		if (!b || ((l->flags & 1) && !m))
			die("out of memory");
		for (y = 0; y < l->h; y++)
			for (x = 0; x < l->w; x++) {
				int sx = i * width + x * width / l->w;
				int sy = y * src->h / l->h;
				u32 c = pixel_of(src, sx, sy);
				int skip = keyed ? c == key : alpha && pixel_of(alpha, sx, sy);

				mix_pixel(b, x, y, c, 255);
				if (m && skip)
					mix_pixel(m, x, y, 0xffffff, 255);
			}
		if (at == -1) {
			if (l->count == l->capacity) {
				l->capacity = MAX(8, l->capacity * 2);
				l->v = realloc(l->v, l->capacity * sizeof(*l->v));
				if (!l->v)
					die("out of memory");
			}
			l->count++;
		} else
			release(l->v[at]);
		l->v[first + i] = (struct pair){ name_thing(b, G_BITMAP),
		    m ? name_thing(m, G_BITMAP) : NULL };
	}
	return first;
}

static W int ImageList_Add(HANDLE h, HANDLE b, HANDLE m)
{ return store(h, -1, b, m, 0, 0, 1); }
static W int ImageList_AddMasked(HANDLE h, HANDLE b, u32 key)
{ return store(h, -1, b, NULL, 1, key, 1); }
static W BOOL ImageList_Replace(HANDLE h, int i, HANDLE b, HANDLE m)
{ return i >= 0 && store(h, i, b, m, 0, 0, 0) >= 0; }

W int
ImageList_ReplaceIcon(HANDLE h, int i, HANDLE icon)
{
	struct icon_info info;
	int index;

	if (!GetIconInfo(icon, &info))
		return -1;
	index = store(h, i, info.color, info.mask, 0, 0, 0);
	delete_thing(info.color);
	delete_thing(info.mask);
	return index;
}

W BOOL
ImageList_Draw(HANDLE h, int i, HANDLE dc, int x, int y, u32 style)
{
	struct images *l;
	struct dc *d;
	struct bitmap *b, *m;
	POINT pt = { x, y };
	RECT r, q;
	int j;
	LOCKED;

	if (!(l = list_of(h)) || i < 0 || i >= l->count ||
	    !(d = thing_of(dc, G_DC)) || !touch_dc(d))
		return 0;
	b = thing_of(l->v[i].color, G_BITMAP);
	m = thing_of(l->v[i].mask, G_BITMAP);
	if (!b)
		return 0;
	to_device(d, &pt, 1);
	r = (RECT){ pt.x, pt.y, pt.x + l->w, pt.y + l->h };
	shift(&r, d->ox, d->oy);
	for (j = 0; j < d->eff.n; j++) {
		if (!cross(&q, &r, d->eff.r + j))
			continue;
		for (y = q.top; y < q.bottom; y++)
			for (x = q.left; x < q.right; x++) {
				int u = x - r.left, v = y - r.top;
				u32 c = pixel_of(b, u, v);
				int skip = m && pixel_of(m, u, v);

				if (style & 16)
					c = skip ? 0xffffff : 0;
				else if (skip && !(style & 32)) {
					if ((style & 1) || l->back == ~0u)
						continue;
					c = (l->back & 255) << 16 | (l->back & 0xff00) |
					    (l->back >> 16 & 255);
				}
				mix_pixel(d->bm, x, y, c, 255);
			}
		damaged(d->win, &q);
	}
	return 1;
}

const struct export image_exports[] = {
	F(ImageList_Create), F(ImageList_Destroy), F(ImageList_Add),
	F(ImageList_AddMasked), F(ImageList_Replace), F(ImageList_ReplaceIcon),
	F(ImageList_Remove), F(ImageList_GetImageInfo), F(ImageList_GetImageCount),
	F(ImageList_SetBkColor), F(ImageList_SetIconSize), F(ImageList_Draw), END
};
