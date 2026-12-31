/*
 * Handles.  A file's object holds a descriptor of this system, and the C
 * run-time's descriptors are the same numbers, so the two see one another's
 * changes: what _dup2() puts in place of 1 is what GetStdHandle() returns.
 */
#include "winrun.h"
#include <sys/wait.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static struct object **table;
static size_t table_size;

struct object *
new_object(enum kind kind)
{
	struct object *o = calloc(1, sizeof(*o));

	if (o == NULL)
		die("out of memory");
	o->kind = kind;
	o->fd = -1;
	return o;
}

static void
grow(size_t n)
{
	if (n <= table_size)
		return;
	if ((table = realloc(table, n * sizeof(*table))) == NULL)
		die("out of memory");
	while (table_size < n)
		table[table_size++] = NULL;
}

/* The handle's value is 4, 8, 12...: never one of the pseudo handles. */
HANDLE
new_handle(struct object *o)
{
	size_t i;
	LOCKED;

	for (i = 0; i < table_size && table[i] != NULL; i++)
		;
	if (i == table_size)
		grow(table_size ? table_size * 2 : 32);
	table[i] = o;
	o->refs++;
	return (HANDLE)((i + 1) * 4);
}

struct object *
object_of(HANDLE h, enum kind kind)
{
	size_t i = (size_t)h / 4 - 1;
	LOCKED;

	if (h == THIS_THREAD && (kind == 0 || kind == H_THREAD))
		return me->object;
	if (((size_t)h & 3) != 0 || i >= table_size || table[i] == NULL ||
	    (kind != 0 && table[i]->kind != kind)) {
		last_error = ERROR_INVALID_HANDLE;
		return NULL;
	}
	return table[i];
}

int
fd_of(HANDLE h)
{
	struct object *o = object_of(h, H_FILE);

	return o != NULL ? o->fd : -1;
}

HANDLE
handle_of_fd(int fd)
{
	struct object *o;
	size_t i;
	LOCKED;

	for (i = 0; i < table_size; i++)
		if (table[i] != NULL && table[i]->kind == H_FILE &&
		    table[i]->fd == fd)
			return (HANDLE)((i + 1) * 4);
	if (fcntl(fd, F_GETFD) == -1) {
		last_error = ERROR_INVALID_HANDLE;
		return NULL;
	}
	o = new_object(H_FILE);
	o->fd = fd;
	o->inherit = 1;
	return new_handle(o);
}

struct object *
named_object(const char *name)
{
	size_t i;

	for (i = 0; i < table_size; i++)
		if (table[i] != NULL && table[i]->kind != H_FILE &&
		    table[i]->name != NULL && strcmp(table[i]->name, name) == 0)
			return table[i];
	return NULL;
}

void
each_object(void (*f)(struct object *, void *), void *arg)
{
	size_t i;

	for (i = 0; i < table_size; i++)
		if (table[i] != NULL)
			f(table[i], arg);
}

/* Under lock(), like everything that counts references. */
void
let_go(struct object *o)
{
	if (--o->refs > 0)
		return;
	if (o->fd >= 0)
		close(o->fd);
	if (o->path != NULL) {
		unlink(o->path);
		free(o->path);
	}
	if (o->kind == H_FIND)
		find_close(o->find);
	if (o->kind == H_PROCESS && !o->done)
		(void)waitpid(o->pid, NULL, WNOHANG);
	free(o->name);
	free(o);
}

BOOL
close_handle(HANDLE h)
{
	struct object *o;
	LOCKED;

	if (h == INVALID || h == THIS_THREAD)
		return 1;
	if ((o = object_of(h, 0)) == NULL)
		return 0;
	table[(size_t)h / 4 - 1] = NULL;
	let_go(o);
	return 1;
}

/* A descriptor was closed: its handle, if it has one, goes with it. */
void
forget_fd(int fd)
{
	struct object *o;
	size_t i;
	LOCKED;

	for (i = 0; fd >= 0 && i < table_size; i++)
		if ((o = table[i]) != NULL && o->kind == H_FILE && o->fd == fd) {
			table[i] = NULL;
			o->fd = -1;
			let_go(o);
			return;
		}
}

/* close(2) of a descriptor that may have a handle. */
int
close_fd(int fd)
{
	size_t i;
	LOCKED;

	if (fd >= 0)
		for (i = 0; i < table_size; i++)
			if (table[i] != NULL && table[i]->kind == H_FILE &&
			    table[i]->fd == fd) {
				close_handle((HANDLE)((i + 1) * 4));
				return 0;
			}
	return close(fd);
}

/*
 * CreateProcess with handles to inherit: the child has to know them by the
 * same numbers.  "8:5," is handle 8, descriptor 5; "8:5=4096," is shared
 * memory of that size.
 */
#define MOST_HANDLES	4096

static int
passes_on(const struct object *o)
{
	return o != NULL && o->inherit && o->fd > 2 && (o->kind == H_FILE ||
	    (o->kind == H_MAPPING && o->shared));
}

char *
list_handles(void)
{
	char *s = malloc(table_size * 48 + 1), *p = s;
	size_t i;

	if (s == NULL)
		die("out of memory");
	*p = '\0';
	for (i = 0; i < table_size && i < MOST_HANDLES; i++)
		if (passes_on(table[i])) {
			p += sprintf(p, "%zu:%d", (i + 1) * 4, table[i]->fd);
			if (table[i]->kind == H_MAPPING)
				p += sprintf(p, "=%llu",
				    (unsigned long long)table[i]->size);
			p += sprintf(p, ",");
		}
	return s;
}

/* In the child, before the exec. */
void
keep_handles(void)
{
	size_t i;

	for (i = 0; i < table_size && i < MOST_HANDLES; i++)
		if (passes_on(table[i]))
			fcntl(table[i]->fd, F_SETFD, 0);
}

/* The list came through the environment, where anybody can write. */
void
take_handles(const char *s)
{
	unsigned long h, fd;
	u64 size;
	struct object *o;
	char *e;

	for (; *s; s = e + 1) {
		h = strtoul(s, &e, 10);
		if (*e != ':')
			return;
		fd = strtoul(e + 1, &e, 10);
		size = *e == '=' ? strtoull(e + 1, &e, 10) : 0;
		if (*e != ',')
			return;
		if (h == 0 || (h & 3) != 0 || h / 4 > MOST_HANDLES ||
		    fd < 3 || fd > INT_MAX || (h / 4 <= table_size &&
		    table[h / 4 - 1] != NULL) ||
		    fcntl(fd, F_SETFD, FD_CLOEXEC) != 0)
			continue;
		grow(h / 4);
		o = new_object(size != 0 ? H_MAPPING : H_FILE);
		o->fd = fd;
		o->size = size;
		o->shared = size != 0;
		o->inherit = o->refs = 1;
		table[h / 4 - 1] = o;
	}
}

/* FILE_FLAG_DELETE_ON_CLOSE holds for handles nobody closed, too. */
void
delete_on_exit(void)
{
	size_t i;

	for (i = 0; i < table_size; i++)
		if (table[i] != NULL && table[i]->path != NULL)
			unlink(table[i]->path);
}
