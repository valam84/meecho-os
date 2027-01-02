/* Module contexts live with the loaded PE images. winrun has no WinSxS
 * store or redirected assemblies. Only the basic query is supported. */
#include "gui.h"
#include <stdlib.h>
#include <string.h>

struct activation {
	HANDLE context;
	u64 cookie;
};
static __thread struct activation stack[64];
static __thread unsigned depth;
static __thread u32 serial;

static HANDLE
context_for(struct module *m)
{
	/* Use a loaded image's module record as an opaque, process-lifetime
	 * handle, distinct from its HMODULE (the image base). */
	return m && !m->tables ? (HANDLE)m : NULL;
}

static int
known(HANDLE h)
{
	struct module *m;

	for (m = modules; m; m = m->next)
		if (h == m && !m->tables)
			return 1;
	return 0;
}

static W BOOL
ActivateActCtx(HANDLE h, u64 *cookie)
{
	LOCKED;
	if (!cookie || depth == NELEM(stack))
		return fail(ERROR_INVALID_PARAMETER);
	if (h && !known(h))
		return fail(ERROR_INVALID_HANDLE);
	*cookie = (u64)my_id << 32 | ++serial;
	stack[depth++] = (struct activation){ h, *cookie };
	return 1;
}

static W BOOL
DeactivateActCtx(u32 flags, u64 cookie)
{
	unsigned n = depth;

	if (flags & ~1u)
		return fail(ERROR_INVALID_PARAMETER);
	while (n && stack[n-1].cookie != cookie)
		n--;
	if (!n || (!flags && n != depth))
		return fail(ERROR_INVALID_PARAMETER);
	depth = n-1;
	return 1;
}

static HANDLE
current_context(void)
{
	return depth ? stack[depth-1].context : context_for(the_program);
}

static W BOOL
QueryActCtxW(u32 flags, HANDLE h, const void *index, u32 what, void *data,
    u64 room, u64 *needed)
{
	struct module *m;
	LOCKED;

	if (what != 1)
		return fail(ERROR_NOT_SUPPORTED);
	switch (flags & ~0x80000000u) {
	case 0:
		if (!h)
			h = context_for(the_program);
		else if (!known(h))
			return fail(ERROR_INVALID_HANDLE);
		break;
	case 4:
		if (h)
			return fail(ERROR_INVALID_PARAMETER);
		h = current_context();
		break;
	case 8: case 16:
		m = module_at(h);
		if (!m || (flags & 8 && m->base != h))
			return fail(ERROR_INVALID_HANDLE);
		h = context_for(m);
		break;
	default:
		return fail(ERROR_INVALID_PARAMETER);
	}
	if (needed)
		*needed = 16;
	if (room < 16 || !data)
		return fail(ERROR_INSUFFICIENT_BUFFER);
	memset(data, 0, 16);
	FIELD(HANDLE, data, 0) = h;
	return 1;
}

static W BOOL
FindActCtxSectionStringW(u32 flags, const void *guid, u32 section,
    const wc *key, void *data)
{
	if (!key || !section || guid || (flags & ~7u))
		return fail(ERROR_INVALID_PARAMETER);
	/* No DLL, window class, or COM server redirections are installed. */
	return fail(14007);	/* ERROR_SXS_KEY_NOT_FOUND */
}

const struct export actctx_exports[] = {
	F(ActivateActCtx), F(DeactivateActCtx), F(QueryActCtxW),
	F(FindActCtxSectionStringW), END
};
