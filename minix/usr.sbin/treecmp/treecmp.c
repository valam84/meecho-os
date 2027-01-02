/* treecmp - is one directory tree the copy of another?  See treecmp.8.
 *
 * One process for all of it: a cmp(1) for every file of a system took longer
 * than copying them.
 */
#include <sys/types.h>
#include <sys/stat.h>

#include <err.h>
#include <fcntl.h>
#include <fts.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int
same_file(const char *a, const char *b)
{
	static char one[65536], two[65536];
	ssize_t n;
	int fa, fb = -1, same = 0;

	if ((fa = open(a, O_RDONLY)) >= 0 && (fb = open(b, O_RDONLY)) >= 0) {
		while ((n = read(fa, one, sizeof(one))) > 0)
			if (read(fb, two, sizeof(two)) != n ||
			    memcmp(one, two, n) != 0)
				break;
		same = n == 0 && read(fb, two, 1) == 0;
	}
	if (fa >= 0)
		close(fa);
	if (fb >= 0)
		close(fb);
	return same;
}

static int
same_link(const char *a, const char *b)
{
	char one[PATH_MAX], two[PATH_MAX];
	ssize_t n = readlink(a, one, sizeof(one));

	return n >= 0 && readlink(b, two, sizeof(two)) == n &&
	    memcmp(one, two, n) == 0;
}

int
main(int argc, char **argv)
{
	const char *except = NULL;
	char path[PATH_MAX], *top[2];
	struct stat st;
	const struct stat *was;
	FTS *fts;
	FTSENT *e;
	size_t skip;
	int c, same, bad = 0;

	setprogname(argv[0]);
	while ((c = getopt(argc, argv, "x:")) != -1) {
		if (c != 'x')
			goto usage;
		except = optarg;
	}
	if (argc - optind != 2) {
usage:
		fprintf(stderr, "usage: %s [-x name] original copy\n",
		    getprogname());
		return 2;
	}
	top[0] = argv[optind];
	top[1] = NULL;
	skip = strlen(top[0]);

	/* Both names may be relative: stay where they are meant. */
	if ((fts = fts_open(top, FTS_PHYSICAL | FTS_NOCHDIR, NULL)) == NULL)
		err(2, "%s", top[0]);
	while ((e = fts_read(fts)) != NULL) {
		if (e->fts_info == FTS_DP)
			continue;
		if (except != NULL && e->fts_level == 1 &&
		    strcmp(e->fts_name, except) == 0) {
			fts_set(fts, e, FTS_SKIP);
			continue;
		}
		snprintf(path, sizeof(path), "%s%s", argv[optind + 1],
		    e->fts_path + skip);
		was = e->fts_statp;
		same = e->fts_info != FTS_ERR && e->fts_info != FTS_DNR &&
		    e->fts_info != FTS_NS && lstat(path, &st) == 0 &&
		    (st.st_mode & S_IFMT) == (was->st_mode & S_IFMT) &&
		    /* cp(1) cannot set the owner and mode of a link. */
		    (S_ISLNK(st.st_mode) || (st.st_mode == was->st_mode &&
		    st.st_uid == was->st_uid && st.st_gid == was->st_gid));
		if (same && S_ISREG(st.st_mode))
			same = same_file(e->fts_path, path);
		else if (same && S_ISLNK(st.st_mode))
			same = same_link(e->fts_path, path);
		else if (same && (S_ISCHR(st.st_mode) || S_ISBLK(st.st_mode)))
			same = st.st_rdev == was->st_rdev;
		if (!same) {
			printf("%s\n", path);
			bad = 1;
		}
	}
	return bad;
}
