/* Looking through a directory with a Windows pattern. */
#include "winrun.h"
#include <sys/stat.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct finder {
	DIR *dir;
	char *where;
	wc *pattern;
	char name[NAME_MAX + 1];
};

/* When a name does not fit, let the last star take one character more. */
static int
matches(const wc *p, const wc *s)
{
	const wc *star = NULL, *from = NULL;

	while (*s) {
		if (*p == '*') {
			star = ++p;
			from = s;
		} else if (*p == '?' || (*p && upper16(*p) == upper16(*s))) {
			p++;
			s++;
		} else if (star != NULL) {
			p = star;
			s = ++from;
		} else
			return 0;
	}
	while (*p == '*')
		p++;
	return *p == 0;
}

struct finder *
find_open(const char *pattern)
{
	struct finder *f;
	char *copy = strdup(pattern), *p, *last = copy;

	for (p = copy; *p; p++)
		if (*p == '\\' || *p == '/' || (*p == ':' && p == copy + 1))
			last = p + 1;
	if (*last == '\0') {
		free(copy);
		last_error = ERROR_FILE_NOT_FOUND;
		return NULL;
	}
	if ((f = calloc(1, sizeof(*f))) == NULL)
		die("out of memory");
	/* "*.*" is every name, also one without a dot. */
	f->pattern = dup16(strcmp(last, "*.*") == 0 ? "*" : last);
	*last = '\0';
	f->where = unix_path(copy);
	free(copy);
	if ((f->dir = opendir(f->where)) == NULL) {
		last_error = errno == ENOENT || errno == ENOTDIR ? 3 :
		    win_error(errno);
		find_close(f);
		return NULL;
	}
	return f;
}

const char *
find_next(struct finder *f, struct stat *st)
{
	struct dirent *de;
	wc name[NAME_MAX + 1];
	char path[PATH_MAX];

	while ((de = readdir(f->dir)) != NULL) {
		if (to16(de->d_name, strlen(de->d_name) + 1, name,
		    NELEM(name)) > NELEM(name) || !matches(f->pattern, name))
			continue;
		snprintf(path, sizeof(path), "%s/%s", f->where, de->d_name);
		if (stat(path, st) != 0 && lstat(path, st) != 0)
			continue;
		strlcpy(f->name, de->d_name, sizeof(f->name));
		return f->name;
	}
	last_error = ERROR_NO_MORE_FILES;
	return NULL;
}

void
find_close(struct finder *f)
{
	if (f->dir != NULL)
		closedir(f->dir);
	free(f->where);
	free(f->pattern);
	free(f);
}
