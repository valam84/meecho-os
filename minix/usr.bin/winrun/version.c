/* Read RT_VERSION from disk, without loading a DLL or running its entry. */
#include "gui.h"
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static u8 *
resource(u8 *file, size_t size, u32 *length)
{
	u8 *pe, *sec, *root, *d;
	u32 at, n, opt, rva, bytes, i, depth;

	if (size < 64 || memcmp(file, "MZ", 2))
		return NULL;
	at = FIELD(u32, file, 60);
	if (at > size - 24)
		return NULL;
	pe = file + at;
	if (memcmp(pe, "PE\0\0", 4))
		return NULL;
	n = FIELD(u16, pe, 6);
	opt = FIELD(u16, pe, 20);
	if (at + 24ULL + opt + n * 40ULL > size || opt < 136)
		return NULL;
	sec = pe + 24 + opt;
	at = FIELD(u16, pe, 24) == 0x20b ? 152 : 136;
	rva = FIELD(u32, pe, at);
	bytes = FIELD(u32, pe, at + 4);
	if (!rva || bytes < 16)
		return NULL;
	for (i = 0; i < n; i++, sec += 40) {
		u32 v = FIELD(u32, sec, 12), raw = FIELD(u32, sec, 16);
		u64 offset = (u64)FIELD(u32, sec, 20) + (rva - v);

		if (rva >= v && (u64)(rva - v) + bytes <= raw &&
		    offset + bytes <= size) {
			root = file + offset;
			break;
		}
	}
	if (i == n)
		return NULL;
	d = root;
	for (depth = 0; depth < 3; depth++) {
		n = FIELD(u16, d, 12) + FIELD(u16, d, 14);
		d += 16;
		if (d - root + n * 8 > bytes)
			return NULL;
		for (i = 0; i < n; i++, d += 8)
			if (depth || FIELD(u32, d, 0) == 16)
				break;
		if (i == n)
			return NULL;
		at = FIELD(u32, d, 4) & 0x7fffffff;
		if (at > bytes - 16)
			return NULL;
		d = root + at;
	}
	at = FIELD(u32, d, 0) - rva;
	*length = FIELD(u32, d, 4);
	if (at > bytes || *length > bytes - at || *length < 6 ||
	    FIELD(u16, root, at) > *length)
		return NULL;
	return root + at;
}

/* Space after the resource belongs to VerQueryValueA's converted text. */
static u32
version_info(const char *name, u32 room, void *out)
{
	char *path = unix_path(name);
	int fd = path ? open(path, O_RDONLY) : -1;
	struct stat st;
	u8 *file, *p;
	u32 length = 0;

	free(path);
	if (fd < 0)
		return fail(ERROR_FILE_NOT_FOUND);
	if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size < 64 ||
	    (file = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0)) == MAP_FAILED) {
		close(fd);
		return fail(1812);
	}
	close(fd);
	p = resource(file, st.st_size, &length);
	if (p && length <= 65536 && (!out || room >= length * 3)) {
		if (out)
			memcpy(out, p, length);
	} else
		length = fail(p ? ERROR_INSUFFICIENT_BUFFER : 1813);
	munmap(file, st.st_size);
	return length * 3;
}

static W u32
GetFileVersionInfoSizeA(const char *path, u32 *unused)
{
	if (unused)
		*unused = 0;
	return version_info(path, 0, NULL);
}

static W u32
GetFileVersionInfoSizeW(const wc *path, u32 *unused)
{
	char *s = dup8(path);
	u32 n = GetFileVersionInfoSizeA(s, unused);
	free(s);
	return n;
}

static W BOOL GetFileVersionInfoA(const char *path, u32 handle, u32 n, void *out)
{ return out && version_info(path, n, out) != 0; }

static W BOOL
GetFileVersionInfoW(const wc *path, u32 handle, u32 n, void *out)
{
	char *s = dup8(path);
	BOOL ok = GetFileVersionInfoA(s, handle, n, out);
	free(s);
	return ok;
}

static BOOL
query(u8 *block, const wc *sub, void **out, u32 *len, int ansi)
{
	u32 at = 0, end = FIELD(u16, block, 0), pos, n, value, size;
	int text;

	*out = NULL;
	*len = 0;
	for (;;) {
		if (at + 6 > end || FIELD(u16, block, at) < 6 ||
		    at + FIELD(u16, block, at) > end)
			return 0;
		end = at + FIELD(u16, block, at);
		n = FIELD(u16, block, at + 2);
		text = FIELD(u16, block, at + 4) == 1;
		for (pos = at + 6; pos + 2 <= end && FIELD(wc, block, pos); pos += 2)
			;
		if (pos + 2 > end)
			return 0;
		value = ROUND(pos + 2, 4);
		size = text ? n * 2 : n;
		if (value + size > end)
			return 0;
		while (*sub == '\\')
			sub++;
		if (!*sub)
			break;
		for (at = ROUND(value + size, 4); at + 6 <= end; at = ROUND(at + size, 4)) {
			u32 j;
			size = FIELD(u16, block, at);
			if (size < 8 || at + size > end)
				return 0;
			for (j = 0; 8 + 2*j <= size && sub[j] && sub[j] != '\\' &&
			    upper16(sub[j]) == upper16(FIELD(wc, block, at + 6 + 2*j)); j++)
				;
			if (8 + 2*j <= size && !FIELD(wc, block, at + 6 + 2*j) &&
			    (!sub[j] || sub[j] == '\\')) {
				sub += j;
				break;
			}
		}
	}
	if (ansi && text) {
		*out = block + FIELD(u16, block, 0) + 2 * value;
		n = to8((wc *)(block + value), n, *out, 2 * size);
	} else
		*out = block + value;
	*len = n;
	return 1;
}

static W BOOL VerQueryValueW(u8 *block, const wc *sub, void **out, u32 *len)
{ return query(block, sub, out, len, 0); }

static W BOOL
VerQueryValueA(u8 *block, const char *sub, void **out, u32 *len)
{
	wc *s = dup16(sub);
	BOOL ok = query(block, s, out, len, 1);
	free(s);
	return ok;
}

const struct export version_exports[] = {
	F(GetFileVersionInfoSizeA), F(GetFileVersionInfoSizeW), F(GetFileVersionInfoA),
	F(GetFileVersionInfoW), F(VerQueryValueA), F(VerQueryValueW), END
};
