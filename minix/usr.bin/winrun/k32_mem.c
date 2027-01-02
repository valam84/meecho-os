/*
 * kernel32: memory.  Reserved memory is ordinary memory here: this system
 * gives a page when it is touched, so reserving costs nothing but addresses.
 * Page protection is remembered for VirtualQuery() and not enforced: the
 * system has no mprotect() yet.
 */
#include "winrun.h"
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <stdlib.h>
#include <string.h>

#define MAGIC	0x57494e52554e4dULL

u64 the_heap;

/* The size stands in front of the block: HeapSize() and _msize() ask. */
void *
w_alloc(u64 n, int zero)
{
	u64 *p;

	if (n > 1ULL << 40)
		return NULL;
	p = zero ? calloc(1, n + 16) : malloc(n + 16);
	if (p == NULL)
		return NULL;
	p[0] = n;
	p[1] = MAGIC;
	return p + 2;
}

u64
w_size(const void *q)
{
	const u64 *p = q;

	if (p[-1] != MAGIC)
		unsupported("a pointer that no allocation returned");
	return p[-2];
}

void *
w_realloc(void *q, u64 n, int zero)
{
	u64 old, *p;

	if (q == NULL)
		return w_alloc(n, zero);
	old = w_size(q);
	if (n > 1ULL << 40 || (p = realloc((u64 *)q - 2, n + 16)) == NULL)
		return NULL;
	p[0] = n;
	if (zero && n > old)
		memset((u8 *)(p + 2) + old, 0, n - old);
	return p + 2;
}

void
w_free(void *q)
{
	if (q == NULL)
		return;
	(void)w_size(q);
	((u64 *)q)[-1] = 0;
	free((u64 *)q - 2);
}

static W HANDLE GetProcessHeap(void) { return &the_heap; }
static W HANDLE HeapCreate(u32 flags, u64 first, u64 max) { return &the_heap; }
static W BOOL HeapDestroy(HANDLE h) { return 1; }
static W void *HeapAlloc(HANDLE h, u32 flags, u64 n)
{ return w_alloc(n, flags & 8); }
static W BOOL HeapFree(HANDLE h, u32 flags, void *p) { w_free(p); return 1; }
static W u64 HeapSize(HANDLE h, u32 flags, const void *p) { return w_size(p); }
static W BOOL HeapValidate(HANDLE h, u32 flags, const void *p) { return 1; }
static W BOOL HeapSetInformation(HANDLE h, int c, void *i, u64 n) { return 1; }

static W void *
HeapReAlloc(HANDLE h, u32 flags, void *p, u64 n)
{
	if (flags & 0x10)		/* HEAP_REALLOC_IN_PLACE_ONLY */
		return n <= w_size(p) ? p : NULL;
	return w_realloc(p, n, flags & 8);
}

/* A "movable" block is one that never moves: its handle is its address. */
static W void *LocalAlloc(u32 flags, u64 n) { return w_alloc(n, flags & 0x40); }
static W void *LocalReAlloc(void *p, u64 n, u32 flags)
{ return w_realloc(p, n, flags & 0x40); }
static W void *LocalFree(void *p) { w_free(p); return NULL; }
static W u64 LocalSize(const void *p) { return w_size(p); }
static W HANDLE GlobalHandle(void *p)
{
	if (!p || (u64)p < 65536 || ((u64 *)p)[-1] != MAGIC)
		return fail(ERROR_INVALID_HANDLE), NULL;
	return p;
}
static W u32 GlobalFlags(void *p)
{
	return GlobalHandle(p) ? 0 : 0x8000;
}
static W void *GlobalLock(void *p) { return p; }
static W BOOL GlobalUnlock(void *p) { last_error = 0; return 0; }

/* ---- VirtualAlloc ---- */

static struct region {
	struct region *next;
	u8 *base;
	u64 size;
	u16 *pages;		/* the protection of each; 0: only reserved */
} *regions;

static struct region *
region_at(const void *p)
{
	struct region *r;

	for (r = regions; r != NULL; r = r->next)
		if ((const u8 *)p >= r->base && (const u8 *)p < r->base + r->size)
			return r;
	return NULL;
}

static void
set_pages(struct region *r, const u8 *where, u64 size, u32 protect)
{
	u64 i = (where - r->base) / PAGE,
	    end = (ROUND((u64)where + size, PAGE) - (u64)r->base) / PAGE;

	for (; i < end; i++)
		r->pages[i] = protect;
}

static W void *
VirtualAlloc(void *where, u64 size, u32 type, u32 protect)
{
	const int prot = PROT_READ | PROT_WRITE | PROT_EXEC;
	struct region *r;
	u8 *p, *a;
	LOCKED;

	if (size == 0 || size > 1ULL << 46)
		return fail(ERROR_INVALID_PARAMETER), NULL;
	/* Committing inside a reservation: the memory is there. */
	if (!(type & 0x2000) && where != NULL) {
		if ((r = region_at(where)) == NULL ||
		    size > (u64)(r->base + r->size - (u8 *)where))
			return fail(ERROR_INVALID_ADDRESS), NULL;
		set_pages(r, where, size, protect);
		return (void *)((u64)where & ~(PAGE - 1));
	}
	if (where != NULL) {
		size = ROUND((u64)where + size, PAGE) - ((u64)where & ~0xffffULL);
		where = (void *)((u64)where & ~0xffffULL);
		p = mmap(where, size, prot, MAP_PRIVATE | MAP_ANON, -1, 0);
		if (p != MAP_FAILED && p != where) {
			munmap(p, size);
			p = MAP_FAILED;
		}
		if (p == MAP_FAILED)
			return fail(ERROR_INVALID_ADDRESS), NULL;
		a = p;
	} else {
		/* Windows aligns to 64 KB, and programs count on it. */
		size = ROUND(size, PAGE);
		p = mmap(NULL, size + 0x10000, prot, MAP_PRIVATE | MAP_ANON,
		    -1, 0);
		if (p == MAP_FAILED)
			return fail(ERROR_NOT_ENOUGH_MEMORY), NULL;
		a = (u8 *)ROUND((u64)p, 0x10000);
		if (a > p)
			munmap(p, a - p);
		if (a + size < p + size + 0x10000)
			munmap(a + size, p + 0x10000 - a);
	}
	if ((r = malloc(sizeof(*r))) == NULL ||
	    (r->pages = calloc(size / PAGE, sizeof(*r->pages))) == NULL)
		die("out of memory");
	r->base = a;
	r->size = size;
	if (type & 0x1000)
		set_pages(r, a, size, protect);
	r->next = regions;
	regions = r;
	return a;
}

static W BOOL
VirtualFree(void *where, u64 size, u32 type)
{
	LOCKED;
	struct region **p, *r = region_at(where);

	if (r == NULL)
		return fail(ERROR_INVALID_ADDRESS);
	if (type & 0x4000) {		/* MEM_DECOMMIT: it reads zero again */
		if (size == 0)
			size = r->base + r->size - (u8 *)where;
		if (size > (u64)(r->base + r->size - (u8 *)where))
			return fail(ERROR_INVALID_PARAMETER);
		size = ROUND((u64)where + size, PAGE) -
		    ((u64)where & ~(PAGE - 1));
		where = (void *)((u64)where & ~(PAGE - 1));
		memset(where, 0, size);
		set_pages(r, where, size, 0);
		return 1;
	}
	if (size != 0 || where != r->base)
		return fail(ERROR_INVALID_PARAMETER);
	munmap(r->base, r->size);
	for (p = &regions; *p != r; p = &(*p)->next)
		;
	*p = r->next;
	free(r->pages);
	free(r);
	return 1;
}

static W BOOL
VirtualProtect(void *where, u64 size, u32 protect, u32 *old)
{
	LOCKED;
	struct region *r = region_at(where);

	if (r == NULL && module_at(where) == NULL)
		return fail(ERROR_INVALID_ADDRESS);
	if (r != NULL) {
		u32 was = r->pages[((u8 *)where - r->base) / PAGE];

		if (was == 0 || size > (u64)(r->base + r->size - (u8 *)where))
			return fail(ERROR_INVALID_ADDRESS);
		if (old != NULL)
			*old = was;
		set_pages(r, where, size, protect);
	} else if (old != NULL)
		*old = 0x40;
	return 1;
}

/* MEMORY_BASIC_INFORMATION, 48 bytes. */
static W u64
VirtualQuery(const void *where, u8 *out, u64 room)
{
	LOCKED;
	struct region *r = region_at(where);
	struct module *m = module_at(where);
	u8 *page = (u8 *)((u64)where & ~(PAGE - 1)), *base, *end;
	u32 state = 0x40;
	u8 *low = FIELD(u8 *, teb, 0x10), *high = FIELD(u8 *, teb, 0x08);

	if (room < 48 || (u64)where >= 0xf0000000)
		return fail(ERROR_INVALID_PARAMETER);
	memset(out, 0, 48);
	if (r != NULL) {
		u64 i = (page - r->base) / PAGE;

		state = r->pages[i];
		for (end = page; end < r->base + r->size &&
		    r->pages[i] == state; i++)
			end += PAGE;
		base = r->base;
	} else if (m != NULL)
		base = m->base, end = m->base + m->size;
	else if (page >= low && page < high)
		base = low, end = high;
	else {
		FIELD(u8 *, out, 0) = page;
		FIELD(u64, out, 24) = PAGE;
		FIELD(u32, out, 32) = 0x10000;		/* MEM_FREE */
		FIELD(u32, out, 36) = 1;
		return 48;
	}
	FIELD(u8 *, out, 0) = page;
	FIELD(u8 *, out, 8) = base;
	FIELD(u32, out, 16) = state != 0 ? state : 1;
	FIELD(u64, out, 24) = end - page;
	FIELD(u32, out, 32) = state != 0 ? 0x1000 : 0x2000;	/* or reserved */
	FIELD(u32, out, 36) = state;
	FIELD(u32, out, 40) = m != NULL ? 0x1000000 : 0x20000;
	return 48;
}

static W BOOL FlushInstructionCache(HANDLE h, const void *p, u64 n) { return 1; }
static W u64 GetLargePageMinimum(void) { return 0; }

static W BOOL
GlobalMemoryStatusEx(u8 *m)
{
	int mib[2] = { CTL_HW, HW_PHYSMEM64 };
	u64 total = 0;
	size_t n = sizeof(total);

	if (sysctl(mib, 2, &total, &n, NULL, 0) != 0 || total == 0)
		total = 256ULL << 20;
	FIELD(u32, m, 4) = 50;
	FIELD(u64, m, 8) = FIELD(u64, m, 24) = total;
	FIELD(u64, m, 16) = FIELD(u64, m, 32) = total / 2;
	FIELD(u64, m, 40) = 0xf0000000;
	FIELD(u64, m, 48) = 0x80000000;
	FIELD(u64, m, 56) = 0;
	return 1;
}

/* The same, less the last field, with the sizes in 64 bits all along. */
static W void
GlobalMemoryStatus(u8 *m)
{
	u8 ex[64];

	GlobalMemoryStatusEx(ex);
	memcpy(m, ex, 56);
	FIELD(u32, m, 0) = 56;
}

const struct export mem_exports[] = {
	F(GetProcessHeap), F(HeapCreate), F(HeapDestroy), F(HeapAlloc),
	F(HeapFree), F(HeapReAlloc), F(HeapSize), F(HeapValidate),
	F(HeapSetInformation), { "RtlAllocateHeap", HeapAlloc },
	{ "RtlFreeHeap", HeapFree }, F(LocalAlloc), F(LocalReAlloc),
	F(LocalFree), F(LocalSize), { "LocalLock", GlobalLock },
	{ "LocalUnlock", GlobalUnlock }, { "GlobalAlloc", LocalAlloc },
	{ "GlobalReAlloc", LocalReAlloc }, { "GlobalFree", LocalFree },
	F(GlobalFlags), F(GlobalHandle), { "GlobalSize", LocalSize }, F(GlobalLock), F(GlobalUnlock), F(VirtualAlloc), F(VirtualFree),
	F(VirtualProtect), F(VirtualQuery), F(FlushInstructionCache),
	F(GetLargePageMinimum), F(GlobalMemoryStatusEx),
	F(GlobalMemoryStatus),
	END
};
