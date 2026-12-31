/*
 * Sets of points for gdi32 and user32: rectangles that do not overlap.  And
 * the table of everything that has a handle there.
 */
#include "gui.h"
#include <stdlib.h>
#include <string.h>

int
empty(const RECT *r)
{
	return r->left >= r->right || r->top >= r->bottom;
}

int
cross(RECT *out, const RECT *a, const RECT *b)
{
	RECT r = { MAX(a->left, b->left), MAX(a->top, b->top),
	    MIN(a->right, b->right), MIN(a->bottom, b->bottom) };

	if (empty(&r)) {
		*out = (RECT){ 0, 0, 0, 0 };
		return 0;
	}
	*out = r;
	return 1;
}

void
join(RECT *a, const RECT *b)
{
	if (empty(b))
		return;
	if (empty(a)) {
		*a = *b;
		return;
	}
	a->left = MIN(a->left, b->left);
	a->top = MIN(a->top, b->top);
	a->right = MAX(a->right, b->right);
	a->bottom = MAX(a->bottom, b->bottom);
}

void
shift(RECT *r, int x, int y)
{
	r->left += x;
	r->right += x;
	r->top += y;
	r->bottom += y;
}

void
rgn_free(struct region *g)
{
	free(g->r);
	*g = NO_REGION;
}

static void
append(struct region *g, int left, int top, int right, int bottom)
{
	if (left >= right || top >= bottom)
		return;
	if (g->n == g->room) {
		g->room = g->room ? g->room * 2 : 4;
		if ((g->r = realloc(g->r, g->room * sizeof(RECT))) == NULL)
			die("out of memory");
	}
	g->r[g->n++] = (RECT){ left, top, right, bottom };
}

void
rgn_rect(struct region *g, const RECT *r)
{
	g->n = 0;
	append(g, r->left, r->top, r->right, r->bottom);
}

void
rgn_copy(struct region *g, const struct region *from)
{
	int i;

	if (g == from)
		return;
	g->n = 0;
	for (i = 0; i < from->n; i++)
		append(g, from->r[i].left, from->r[i].top, from->r[i].right,
		    from->r[i].bottom);
}

/* What is left of each rectangle: above, below, and on both sides. */
void
rgn_cut(struct region *g, const RECT *c)
{
	struct region out = NO_REGION;
	RECT x;
	int i;

	for (i = 0; i < g->n && !cross(&x, &g->r[i], c); i++)
		;
	if (i == g->n)
		return;
	for (i = 0; i < g->n; i++) {
		RECT r = g->r[i];

		if (!cross(&x, &r, c)) {
			append(&out, r.left, r.top, r.right, r.bottom);
			continue;
		}
		append(&out, r.left, r.top, r.right, x.top);
		append(&out, r.left, x.top, x.left, x.bottom);
		append(&out, x.right, x.top, r.right, x.bottom);
		append(&out, r.left, x.bottom, r.right, r.bottom);
	}
	free(g->r);
	*g = out;
}

void
rgn_add(struct region *g, const RECT *r)
{
	if (empty(r))
		return;
	rgn_cut(g, r);
	append(g, r->left, r->top, r->right, r->bottom);
}

void
rgn_and(struct region *g, const struct region *b)
{
	struct region out = NO_REGION;
	RECT x;
	int i, j;

	for (i = 0; i < g->n; i++)
		for (j = 0; j < b->n; j++)
			if (cross(&x, &g->r[i], &b->r[j]))
				append(&out, x.left, x.top, x.right, x.bottom);
	free(g->r);
	*g = out;
}

void
rgn_move(struct region *g, int x, int y)
{
	int i;

	for (i = 0; i < g->n; i++)
		shift(&g->r[i], x, y);
}

RECT
rgn_box(const struct region *g)
{
	RECT b = { 0, 0, 0, 0 };
	int i;

	for (i = 0; i < g->n; i++)
		join(&b, &g->r[i]);
	return b;
}

/*
 * A handle is the place in the table and, above it, how often that place has
 * been used: an old handle finds nothing.  Programs keep them in 32 bits, and
 * take numbers below 32 for system colours.
 */
#define THINGS	8192
#define FIRST	0x40
static struct { struct thing *t; u32 use; } table[THINGS];

HANDLE
name_thing(void *v, int type)
{
	static u32 at;
	struct thing *t = v;
	u32 i;

	for (i = 0; i < THINGS; i++, at++)
		if (table[at % THINGS].t == NULL)
			break;
	if (i == THINGS)
		die("more than %d windows, bitmaps, pens and the like",
		    THINGS);
	i = at++ % THINGS;
	table[i].t = t;
	table[i].use = table[i].use % 0x7ffe + 1;
	t->type = type;
	t->h = (HANDLE)(u64)(table[i].use << 16 | (i + FIRST));
	return t->h;
}

void *
thing_of(HANDLE h, int type)
{
	u32 v = (u32)(u64)h, i = (v & 0xffff) - FIRST;

	if (i >= THINGS || table[i].t == NULL || table[i].use != v >> 16 ||
	    (type != 0 && table[i].t->type != type))
		return NULL;
	return table[i].t;
}

void
forget_thing(void *v)
{
	struct thing *t = v;

	table[((u32)(u64)t->h & 0xffff) - FIRST].t = NULL;
}

void *
next_thing(int type, u32 *i)
{
	while (*i < THINGS)
		if (table[(*i)++].t != NULL && table[*i - 1].t->type == type)
			return table[*i - 1].t;
	return NULL;
}
