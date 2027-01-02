/*
 * File names.  The machine has one drive, C:, and its root is /.  Windows
 * does not mind the case of a name and this system does, so a name that does
 * not exist as written is looked up again without it.
 */
#include "winrun.h"
#include <sys/stat.h>
#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static int
is_device(const char *s, const char *name)
{
	size_t n = strlen(name);

	if (strncmp(s, "\\\\.\\", 4) == 0)
		s += 4;
	return strncasecmp(s, name, n) == 0 &&
	    (s[n] == '\0' || (s[n] == ':' && s[n + 1] == '\0'));
}

static int
same_name(const char *a, const char *b)
{
	wc x[NAME_MAX + 1], y[NAME_MAX + 1];
	size_t n = to16(a, strlen(a) + 1, x, NELEM(x));
	size_t m = to16(b, strlen(b) + 1, y, NELEM(y));

	return n == m && n <= NELEM(x) && cmpi16(x, y) == 0;
}

/* Correct the case of each part of the path that exists. */
static void
fix_case(char *path)
{
	struct stat st;
	char *p = path, *e, save;

	if (lstat(path, &st) == 0)
		return;
	while (*p == '/')
		p++;
	while (*p) {
		DIR *d;
		struct dirent *de;

		e = p + strcspn(p, "/");
		save = *e;
		*e = '\0';
		if (lstat(path, &st) != 0) {
			char keep = *p;

			*p = '\0';
			d = opendir(*path ? path : ".");
			*p = keep;
			if (d == NULL) {
				*e = save;
				return;
			}
			while ((de = readdir(d)) != NULL)
				if (strlen(de->d_name) == (size_t)(e - p) &&
				    same_name(de->d_name, p))
					break;
			if (de != NULL)
				memcpy(p, de->d_name, e - p);
			closedir(d);
			if (de == NULL) {
				*e = save;
				return;
			}
		}
		*e = save;
		p = e + strspn(e, "/");
	}
}

/* The name for this system, in memory of its own. */
char *
unix_path(const char *s)
{
	size_t n;
	char *d, *p;

	if (is_device(s, "nul"))
		return strdup("/dev/null");
	if (is_device(s, "con") || is_device(s, "conin$") ||
	    is_device(s, "conout$"))
		return strdup("/dev/tty");
	if (strncmp(s, "\\\\?\\", 4) == 0 || strncmp(s, "\\\\.\\", 4) == 0)
		s += 4;
	if (toupper((u8)s[0]) == 'C' && s[1] == ':')
		s += 2;			/* C:name is C:\name's poor cousin */
	if ((d = strdup(*s ? s : ".")) == NULL)
		die("out of memory");
	for (p = d; *p; p++)
		if (*p == '\\')
			*p = '/';
	/* Windows drops the dots and spaces a name ends with. */
	n = strlen(d);
	while (n > 1 && d[n - 1] == '/')
		d[--n] = '\0';
	while (n > 1 && (d[n - 1] == ' ' || d[n - 1] == '.') &&
	    strcmp(d, "..") != 0 && !(n > 1 && d[n - 2] == '/') &&
	    !(n > 2 && d[n - 2] == '.' && d[n - 3] == '/'))
		d[--n] = '\0';
	fix_case(d);
	return d;
}

/* An absolute path of this system, as Windows spells it. */
char *
win_path(const char *s)
{
	char *d = malloc(strlen(s) + 4), *p;

	if (d == NULL)
		die("out of memory");
	strcpy(d, *s == '/' ? "C:" : "");
	strcat(d, s);
	for (p = d; *p; p++)
		if (*p == '/')
			*p = '\\';
	return d;
}

/* GetFullPathName: from any Windows name to C:\..., without . and .. */
char *
full_path(const char *s)
{
	char cwd[PATH_MAX], *in, *out, *p, *q, *w;

	if (is_device(s, "nul"))
		return strdup("\\\\.\\nul");
	if (strncmp(s, "\\\\?\\", 4) == 0 || strncmp(s, "\\\\.\\", 4) == 0)
		return strdup(s);
	if (isalpha((u8)s[0]) && s[1] == ':') {
		if (toupper((u8)s[0]) != 'C')
			return strdup(s);
		s += 2;
	}
	if (*s == '\\' || *s == '/' || getcwd(cwd, sizeof(cwd)) == NULL)
		cwd[0] = '\0';
	in = malloc(strlen(cwd) + strlen(s) + 2);
	out = malloc(strlen(cwd) + strlen(s) + 3);
	if (in == NULL || out == NULL)
		die("out of memory");
	strcpy(in, cwd);
	strcat(in, "/");
	strcat(in, s);
	for (p = in; *p; p++)
		if (*p == '\\')
			*p = '/';
	q = out;
	for (p = in; *p; ) {
		size_t n;

		p += strspn(p, "/");
		n = strcspn(p, "/");
		if (n == 2 && p[0] == '.' && p[1] == '.') {
			while (q > out && *--q != '/')
				;
		} else if (n > 0 && !(n == 1 && *p == '.')) {
			*q++ = '/';
			memcpy(q, p, n);
			q += n;
		}
		p += n;
	}
	/* A slash at the end stays. */
	if (q == out || (p > in && p[-1] == '/'))
		*q++ = '/';
	*q = '\0';
	w = win_path(out);
	free(in);
	free(out);
	return w;
}

static char *
convert_list(const char *s, char from, char to, char *(*one)(const char *))
{
	char *out = strdup(""), *item, *part, *more;
	size_t n;

	while (*s) {
		n = strcspn(s, (char[]){ from, '\0' });
		item = strndup(s, n);
		part = one(item);
		more = malloc(strlen(out) + strlen(part) + 2);
		if (more == NULL)
			die("out of memory");
		strcpy(more, out);
		if (*more)
			strncat(more, &to, 1);
		strcat(more, part);
		free(out), free(item), free(part);
		out = more;
		s += n;
		if (*s)
			s++;
	}
	return out;
}

char *
win_pathlist(const char *s)
{
	return convert_list(s, ':', ';', win_path);
}

char *
unix_pathlist(const char *s)
{
	return convert_list(s, ';', ':', unix_path);
}

static char *
try_program(const char *dir, const char *name)
{
	static const char *const ends[] = { "", ".exe" };
	struct stat st;
	char *p, *u;
	size_t i;

	for (i = 0; i < NELEM(ends); i++) {
		if (asprintf(&p, "%s%s%s%s", dir, *dir ? "\\" : "", name,
		    ends[i]) < 0)
			die("out of memory");
		u = unix_path(p);
		free(p);
		if (stat(u, &st) == 0 && S_ISREG(st.st_mode))
			return u;
		free(u);
	}
	return NULL;
}

/*
 * Find a program or a DLL the way Windows does: beside the running program,
 * in the current directory, along the PATH.  Returns this system's name.
 */
char *
search_program(const char *name, const char *path)
{
	char *dir, *list, *item, *next, *u;

	if (strpbrk(name, "\\/:") != NULL)
		return try_program("", name);
	dir = strdup(the_program != NULL ? the_program->path : "");
	if ((next = strrchr(dir, '\\')) != NULL)
		*next = '\0';
	u = *dir ? try_program(dir, name) : NULL;
	free(dir);
	if (u != NULL || (u = try_program("", name)) != NULL)
		return u;
	if (path == NULL && (path = get_env("PATH")) == NULL)
		return NULL;
	list = next = strdup(path);
	while (u == NULL && (item = strsep(&next, ";")) != NULL)
		if (*item)
			u = try_program(item, name);
	free(list);
	return u;
}

/* These affect future searches only. System32 names have already been
 * resolved by pe.c. Never fall back to PATH for a restricted DLL search. */
static char *extra_dir;
static u32 default_dirs;
static int safe_mode, permanent;

static W BOOL
SetDllDirectoryW(const wc *dir)
{
	char *name = dup8(dir);
	LOCKED;

	free(extra_dir);
	extra_dir = name;
	return 1;
}

static W BOOL
SetDefaultDllDirectories(u32 flags)
{
	LOCKED;

	if (!flags || (flags & ~0x1e00))
		return fail(ERROR_INVALID_PARAMETER);
	default_dirs = flags & 0x1000 ? 0xe00 : flags;
	return 1;
}

static W BOOL
SetSearchPathMode(u32 mode)
{
	LOCKED;

	if (mode != 1 && mode != 0x10000 && mode != 0x8001)
		return fail(ERROR_INVALID_PARAMETER);
	if (permanent)
		return fail(ERROR_ACCESS_DENIED);
	safe_mode = mode & 1;
	permanent = mode == 0x8001;
	return 1;
}

static char *
exact(const char *dir, const char *file)
{
	struct stat st;
	char *name, *u;

	if (asprintf(&name, "%s%s%s", dir, *dir ? "\\" : "", file) < 0)
		die("out of memory");
	u = unix_path(name);
	free(name);
	if (!stat(u, &st) && S_ISREG(st.st_mode))
		return u;
	free(u);
	return NULL;
}

char *
search_file(const char *name, const char *path, int library)
{
	char *list, *next, *dir, *end, *found = NULL;
	int current, safe;
	LOCKED;

	if (strpbrk(name, "\\/:"))
		return exact("", name);
	current = !path && !(library && (extra_dir || default_dirs));
	safe = safe_mode && !library;
	if (!path && the_program && (!library || !default_dirs || (default_dirs & 512))) {
		dir = strdup(the_program->path);
		if ((end = strrchr(dir, '\\')) != NULL) {
			*end = 0;
			found = exact(dir, name);
		}
		free(dir);
	}
	if (!found && library && extra_dir && *extra_dir &&
	    (!default_dirs || (default_dirs & 1024)))
		found = exact(extra_dir, name);
	if (!found && current && !safe)
		found = exact("", name);
	if (!path && !(library && default_dirs))
		path = get_env("PATH");
	if (!found && path) {
		list = next = strdup(path);
		while (!found && (dir = strsep(&next, ";")) != NULL)
			if (*dir)
				found = exact(dir, name);
		free(list);
	}
	return !found && current && safe ? exact("", name) : found;
}

const struct export path_exports[] = {
	F(SetDllDirectoryW), F(SetDefaultDllDirectories), F(SetSearchPathMode), END
};
