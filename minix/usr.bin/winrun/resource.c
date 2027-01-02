/*
 * The resources of a PE image: a tree of types, names and languages, and
 * what kernel32 and user32 read from it.
 */
#include "gui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Where the module's resources begin, or NULL. */
static u8 *
root_dir(HANDLE m, u8 **base, u32 *limit)
{
	struct module *x;
	u8 *pe;
	u32 at;

	x = m == NULL ? the_program : module_at((void *)((u64)m & ~3UL));
	if (x == NULL || x->tables != NULL)
		return NULL;
	*base = x->base;
	pe = x->base + FIELD(u32, x->base, 0x3c);
	if (FIELD(u32, pe, 0x84) < 3 || (at = FIELD(u32, pe, 0x98)) == 0)
		return NULL;
	if (at > x->size || (*limit = FIELD(u32, pe, 0x9c)) < 16 ||
	    *limit > x->size - at)
		return NULL;
	return x->base + at;
}

/* Below a directory: the entry with that name, or with that number. */
static u8 *
entry(u8 *root, u32 limit, u8 *dir, const wc *name)
{
	int n = FIELD(u16, dir, 12) + FIELD(u16, dir, 14), i, k, len;
	u8 *e = dir + 16;
	wc *s;
	u32 off;

	if (n * 8U > limit - (e - root))
		return NULL;
	for (i = 0; i < n; i++, e += 8) {
		u32 v = FIELD(u32, e, 0);

		if (name == NULL)
			break;
		if ((u64)name < 0x10000) {
			if (v == (u64)name)
				break;
			continue;
		}
		if (!(v & 0x80000000))
			continue;
		off = v & 0x7fffffff;
		if (off > limit - 2)
			return NULL;
		s = (wc *)(root + off);
		len = *s++;
		if (2U * len > limit - off - 2)
			return NULL;
		for (k = 0; k < len && upper16(s[k]) == upper16(name[k]); k++)
			;
		if (k == len && name[k] == 0)
			break;
	}
	if (i == n)
		return NULL;
	off = FIELD(u32, e, 4) & 0x7fffffff;
	return off <= limit - 16 ? root + off : NULL;
}

/* "#12" is the number 12. */
static const wc *
number_name(const wc *n)
{
	u64 v = 0;

	if ((u64)n < 0x10000 || n[0] != '#')
		return n;
	for (n++; *n >= '0' && *n <= '9'; n++)
		v = v * 10 + *n - '0';
	return (wc *)(v & 0xffff);
}

static u8 *
data_entry(HANDLE m, const wc *type, const wc *name, u8 **base)
{
	u32 limit;
	u8 *root = root_dir(m, base, &limit), *d;
	struct module *image;

	if (root == NULL)
		return NULL;
	if ((d = entry(root, limit, root, number_name(type))) == NULL ||
	    (d = entry(root, limit, d, number_name(name))) == NULL)
		return NULL;
	d = entry(root, limit, d, NULL);		/* any language */
	image = module_at(*base);
	if (!d || !image || FIELD(u32, d, 0) > image->size ||
	    FIELD(u32, d, 4) > image->size - FIELD(u32, d, 0))
		return NULL;
	return d;
}

void *
find_resource(HANDLE m, const wc *type, const wc *name, u32 *size)
{
	u8 *base, *d = data_entry(m, type, name, &base);

	if (d == NULL)
		return NULL;
	if (size != NULL)
		*size = FIELD(u32, d, 4);
	return base + FIELD(u32, d, 0);
}

static W HANDLE
FindResourceW(HANDLE m, const wc *name, const wc *type)
{
	u32 limit;
	u8 *base, *root = root_dir(m, &base, &limit), *d;

	if (root == NULL)
		return fail(1812), NULL;	/* ..RESOURCE_DATA_NOT_FOUND */
	if (entry(root, limit, root, number_name(type)) == NULL)
		return fail(1813), NULL;
	if ((d = data_entry(m, type, name, &base)) == NULL)
		return fail(1814), NULL;
	return d;
}
wc *
resource_wide(const char *s)
{
	return (u64)s < 0x10000 ? (wc *)__UNCONST(s) : dup16(s);
}
void
resource_drop(wc *s)
{
	if ((u64)s >= 0x10000)
		free(s);
}
static W HANDLE
FindResourceA(HANDLE m, const char *name, const char *type)
{
	wc *n = resource_wide(name), *t = resource_wide(type);
	HANDLE h = FindResourceW(m, n, t);

	resource_drop(n);
	resource_drop(t);
	return h;
}
static W HANDLE FindResourceExW(HANDLE m, const wc *type, const wc *name, u16 l)
{ return FindResourceW(m, name, type); }
static W HANDLE
LoadResource(HANDLE m, HANDLE r)
{
	u8 *base;
	u32 limit;

	if (r == NULL || root_dir(m, &base, &limit) == NULL)
		return NULL;
	return base + FIELD(u32, r, 0);
}
static W void *LockResource(HANDLE r) { return r; }
static W u32 SizeofResource(HANDLE m, HANDLE r)
{ return r != NULL ? FIELD(u32, r, 4) : 0; }
static W BOOL FreeResource(HANDLE r) { return 0; }

/* Sixteen strings to a resource, each with its length before it. */
static const wc *
string_of(HANDLE m, u32 id, int *len)
{
	const wc *s = find_resource(m, (wc *)6, (wc *)(u64)((id >> 4 & 0xfff)
	    + 1), NULL);
	u32 i;

	if (s == NULL)
		return NULL;
	for (i = 0; i < (id & 15); i++)
		s += *s + 1;
	*len = *s;
	return s + 1;
}
static W int
LoadStringW(HANDLE m, u32 id, wc *out, int n)
{
	int len;
	const wc *s = string_of(m, id, &len);

	if (s == NULL) {
		if (n > 0)
			out[0] = 0;
		return fail(1814);
	}
	if (n == 0) {			/* only where it is */
		*(const wc **)out = s;
		return len;
	}
	len = MIN(len, n - 1);
	memcpy(out, s, len * 2);
	out[len] = 0;
	return len;
}
static W int
LoadStringA(HANDLE m, u32 id, char *out, int n)
{
	int len;
	const wc *s = string_of(m, id, &len);

	if (n <= 0)
		return 0;
	if (s == NULL)
		return out[0] = 0, fail(1814);
	len = MIN((int)to8(s, len, out, n - 1), n - 1);
	out[len] = 0;
	return len;
}

/* The bits come after the colours. */
static struct bitmap *
bitmap_of(HANDLE m, const wc *name)
{
	u8 *h = find_resource(m, (wc *)2, name, NULL);
	u32 size, n, bpp;

	if (h == NULL)
		return fail(1814), NULL;
	size = FIELD(u32, h, 0);
	if (size == 12) {
		bpp = FIELD(u16, h, 10);
		n = bpp <= 8 ? 3 << bpp : 0;
	} else {
		bpp = FIELD(u16, h, 14);
		n = FIELD(u32, h, 32);
		if (n == 0 && bpp <= 8)
			n = 1 << bpp;
		n = n * 4 + (size == 40 && FIELD(u32, h, 16) == 3 ? 12 : 0);
	}
	return from_dib(h, h + size + n, 0);
}
static W HANDLE
LoadBitmapW(HANDLE m, const wc *name)
{
	struct bitmap *b, *n;
	int x, y;
	LOCKED;

	if ((b = bitmap_of(m, name)) == NULL)
		return NULL;
	if ((n = new_bitmap(b->w, b->h, 32)) == NULL)
		die("out of memory");
	for (y = 0; y < b->h; y++)
		for (x = 0; x < b->w; x++)
			FIELD(u32, n->bits, y * n->stride + x * 4) =
			    pixel_of(b, x, y);
	free(b);
	return name_thing(n, G_BITMAP);
}
static W HANDLE
LoadBitmapA(HANDLE m, const char *name)
{
	wc *n = resource_wide(name);
	HANDLE h = LoadBitmapW(m, n);

	resource_drop(n);
	return h;
}
static W HANDLE
LoadImageW(HANDLE m, const wc *name, u32 type, int w, int h, u32 how)
{
	if (type == 2 && !(how & 0x10))
		return load_cursor(m, name, w, h, how);
	if (type == 1 && !(how & 0x10))
		return load_icon(m, name, w, h, how);
	if (type == 0 && !(how & 0x10))
		return LoadBitmapW(m, name);
	if (type == 0)
		return fail(ERROR_NOT_SUPPORTED), NULL;	/* from a file */
	unsupported("LoadImage: image type %u", type);
}
static W HANDLE
LoadImageA(HANDLE m, const char *name, u32 type, int w, int h, u32 how)
{
	wc *n = resource_wide(name);
	HANDLE r = LoadImageW(m, n, type, w, h, how);

	resource_drop(n);
	return r;
}

static W HANDLE
LoadAcceleratorsW(HANDLE m, const wc *name)
{
	u32 size;
	u8 *t = find_resource(m, (wc *)9, name, &size);

	return t != NULL ? make_accel(t, size / 8, 8) : (fail(1814), NULL);
}
static W HANDLE
LoadAcceleratorsA(HANDLE m, const char *name)
{
	wc *n = resource_wide(name);
	HANDLE h = LoadAcceleratorsW(m, n);

	resource_drop(n);
	return h;
}

typedef W BOOL (*enum_name)(HANDLE, const wc *, wc *, i64);

static W BOOL
EnumResourceNamesW(HANDLE m, const wc *type, enum_name proc, i64 arg)
{
	u32 limit, off, count, i, len;
	u8 *base, *root = root_dir(m, &base, &limit), *d;
	wc *name;
	BOOL more;

	if (!root)
		return fail(1812);
	if (!type || !proc)
		return fail(ERROR_INVALID_PARAMETER);
	if (!(d = entry(root, limit, root, number_name(type))))
		return fail(1813);
	count = FIELD(u16, d, 12) + FIELD(u16, d, 14);
	if (count * 8 > limit - (d + 16 - root))
		return fail(1812);
	for (i = 0; i < count; i++) {
		off = FIELD(u32, d, 16 + 8 * i);
		if (off & 0x80000000) {
			off &= 0x7fffffff;
			if (off > limit - 2 ||
			    (len = FIELD(u16, root, off)) * 2 > limit - off - 2)
				return fail(1812);
			if (!(name = calloc(len + 1, 2)))
				return fail(ERROR_NOT_ENOUGH_MEMORY);
			memcpy(name, root + off + 2, len * 2);
			more = proc(m, type, name, arg);
			free(name);
		} else
			more = proc(m, type, (wc *)(u64)(u16)off, arg);
		if (!more)
			return fail(15106);	/* ERROR_RESOURCE_ENUM_USER_STOP */
	}
	return 1;
}

const struct export resource_exports[] = {
	F(EnumResourceNamesW),
	F(FindResourceA), F(FindResourceW), F(FindResourceExW),
	F(LoadResource), F(LockResource), F(SizeofResource), F(FreeResource),
	F(LoadStringA), F(LoadStringW), F(LoadBitmapA), F(LoadBitmapW),
	F(LoadImageA), F(LoadImageW), F(LoadAcceleratorsA),
	F(LoadAcceleratorsW),
	END
};

const u8 *
take(struct reader *r, u32 n)
{
	const u8 *p = r->p;

	if (r->bad || n > (u64)(r->end - p)) {
		r->bad = 1;
		return NULL;
	}
	r->p += n;
	return p;
}

u16
read_word(struct reader *r)
{
	const u8 *p = take(r, 2);
	return p ? FIELD(u16, p, 0) : 0;
}

u32
read_dword(struct reader *r)
{
	const u8 *p = take(r, 4);
	return p ? FIELD(u32, p, 0) : 0;
}

/* Empty, an ordinal, or a zero-terminated string. */
const wc *
field_name(struct reader *r)
{
	const wc *s = (const wc *)r->p;
	u16 v = read_word(r);

	if (v == 0xffff)
		return (wc *)(u64)read_word(r);
	if (!v)
		return NULL;
	while (read_word(r))
		;
	return r->bad ? NULL : s;
}
