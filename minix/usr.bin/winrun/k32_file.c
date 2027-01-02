/* kernel32: files, directories, and what is known about them. */
#include "winrun.h"
#include <sys/param.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#define EPOCH	116444736000000000LL	/* 1601 to 1970, in 100 ns */

/* Call the UTF-8 version of a function with a UTF-16 name. */
#define NARROW(name, w)	char *name = dup8(w)

u32
attributes_of(const struct stat *st)
{
	u32 a = S_ISDIR(st->st_mode) ? ATTR_DIRECTORY : ATTR_ARCHIVE;

	if ((st->st_mode & 0222) == 0)
		a |= ATTR_READONLY;
	return a;
}

u64
filetime_of(const struct timespec *t)
{
	return (u64)((i64)t->tv_sec * 10000000 + t->tv_nsec / 100 + EPOCH);
}

static void
timespec_of(const u64 *ft, struct timespec *t)
{
	if (ft == NULL || *ft == 0) {
		t->tv_sec = 0;
		t->tv_nsec = UTIME_OMIT;
	} else {
		i64 v = (i64)*ft - EPOCH;

		t->tv_sec = v / 10000000;
		t->tv_nsec = v % 10000000 * 100;
		if (t->tv_nsec < 0)
			t->tv_sec--, t->tv_nsec += 1000000000;
	}
}

static HANDLE
create_file(const char *name, u32 access, u32 how, u32 flags)
{
	const int wants_read = (access & 0x80000000) || (access & 0x10000000) ||
	    (access & 1);
	const int wants_write = (access & 0x40000000) ||
	    (access & 0x10000000) || (access & 6);
	char *path;
	struct object *o;
	struct stat st;
	int fd, existed, mode;

	if (*name == '\0') {
		last_error = 3;
		return INVALID;
	}
	path = unix_path(name);
	existed = stat(path, &st) == 0;
	TRACE("CreateFile(%s, %#x, %u)", path, access, how);
	mode = wants_write ? (wants_read ? O_RDWR : O_WRONLY) : O_RDONLY;
	if (existed && S_ISDIR(st.st_mode)) {
		if (!(flags & 0x02000000) || how == 1) {
			free(path);
			last_error = how == 1 ? ERROR_FILE_EXISTS :
			    ERROR_ACCESS_DENIED;
			return INVALID;
		}
		mode = O_RDONLY;
	}
	switch (how) {
	case 1: mode |= O_CREAT | O_EXCL; break;	/* CREATE_NEW */
	case 2: mode |= O_CREAT | O_TRUNC; break;	/* CREATE_ALWAYS */
	case 3: break;					/* OPEN_EXISTING */
	case 4: mode |= O_CREAT; break;			/* OPEN_ALWAYS */
	case 5: mode |= O_TRUNC; break;			/* TRUNCATE_EXISTING */
	default:
		free(path);
		last_error = ERROR_INVALID_PARAMETER;
		return INVALID;
	}
	fd = open(path, mode | O_CLOEXEC | O_NOCTTY,
	    flags & ATTR_READONLY ? 0444 : 0666);
	if (fd < 0) {
		if (errno == EEXIST)
			last_error = ERROR_FILE_EXISTS;
		else
			fail_path(path);
		free(path);
		return INVALID;
	}
	o = new_object(H_FILE);
	o->fd = fd;
	o->name = full_path(name);
	o->append = (access & 4) && !(access & 0x40000002);
	if (flags & 0x04000000)
		o->path = path;
	else
		free(path);
	last_error = existed && (how == 2 || how == 4) ?
	    ERROR_ALREADY_EXISTS : 0;
	return new_handle(o);
}

static W HANDLE
CreateFileA(const char *name, u32 access, u32 share, const u32 *sa, u32 how,
    u32 flags, HANDLE template)
{
	HANDLE h = create_file(name, access, how, flags);

	if (h != INVALID && sa != NULL)
		object_of(h, H_FILE)->inherit = sa[4];
	return h;
}

static W HANDLE
CreateFileW(const wc *name, u32 access, u32 share, const u32 *sa, u32 how,
    u32 flags, HANDLE template)
{
	NARROW(n, name);
	HANDLE h = CreateFileA(n, access, share, sa, how, flags, template);

	free(n);
	return h;
}

/* struct OVERLAPPED: an offset, when the handle was not opened for more. */
static W BOOL
ReadFile(HANDLE h, void *buf, u32 n, u32 *got, u64 *over)
{
	int fd = fd_of(h);
	ssize_t r;

	if (got != NULL)
		*got = 0;
	if (fd < 0)
		return 0;
	r = over != NULL ? pread(fd, buf, n, over[2]) : read(fd, buf, n);
	if (r < 0)
		return fail_errno();
	if (got != NULL)
		*got = r;
	if (over != NULL)
		over[0] = 0, over[1] = r;
	if (r == 0 && n > 0) {
		struct stat st;

		if (over != NULL)
			return fail(38);		/* ERROR_HANDLE_EOF */
		if (fstat(fd, &st) == 0 &&
		    (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode)))
			return fail(ERROR_BROKEN_PIPE);
	}
	return 1;
}

static W BOOL
WriteFile(HANDLE h, const void *buf, u32 n, u32 *put, u64 *over)
{
	struct object *o = object_of(h, H_FILE);
	u32 done = 0;
	ssize_t r;

	if (put != NULL)
		*put = 0;
	if (o == NULL)
		return 0;
	if (o->append)
		lseek(o->fd, 0, SEEK_END);
	while (done < n) {
		r = over != NULL ? pwrite(o->fd, (const u8 *)buf + done,
		    n - done, over[2] + done) :
		    write(o->fd, (const u8 *)buf + done, n - done);
		if (r < 0)
			return fail_errno();
		done += r;
		if (put != NULL)
			*put = done;
	}
	if (over != NULL)
		over[0] = 0, over[1] = done;
	return 1;
}

static W BOOL
CloseHandle(HANDLE h)
{
	return close_handle(h);
}

static W BOOL
SetFilePointerEx(HANDLE h, i64 off, i64 *now, u32 whence)
{
	int fd = fd_of(h);
	off_t r;

	if (fd < 0)
		return 0;
	if (whence > 2)
		return fail(ERROR_INVALID_PARAMETER);
	if ((r = lseek(fd, off, whence)) < 0) {
		fail_errno();
		if (errno == EINVAL)
			last_error = 131;	/* ERROR_NEGATIVE_SEEK */
		return 0;
	}
	if (now != NULL)
		*now = r;
	return 1;
}

static W u32
SetFilePointer(HANDLE h, int low, int *high, u32 whence)
{
	i64 off = high != NULL ? (i64)((u64)(u32)*high << 32 | (u32)low) : low;
	i64 now = 0;

	if (!SetFilePointerEx(h, off, &now, whence))
		return 0xffffffff;
	if (high != NULL)
		*high = now >> 32;
	last_error = 0;
	return now;
}

static W BOOL
SetEndOfFile(HANDLE h)
{
	int fd = fd_of(h);

	if (fd < 0)
		return 0;
	return ftruncate(fd, lseek(fd, 0, SEEK_CUR)) == 0 || fail_errno();
}

static W BOOL
FlushFileBuffers(HANDLE h)
{
	int fd = fd_of(h);

	if (fd < 0)
		return 0;
	return fsync(fd) == 0 || errno == EINVAL || fail_errno();
}

static W BOOL
GetFileSizeEx(HANDLE h, i64 *size)
{
	int fd = fd_of(h);
	struct stat st;

	if (fd < 0)
		return 0;
	if (fstat(fd, &st) != 0)
		return fail_errno();
	*size = st.st_size;
	return 1;
}

static W u32
GetFileSize(HANDLE h, u32 *high)
{
	i64 size = 0;

	if (!GetFileSizeEx(h, &size))
		return 0xffffffff;
	if (high != NULL)
		*high = size >> 32;
	last_error = 0;
	return size;
}

static W u32
GetCompressedFileSizeA(const char *name, u32 *high)
{
	char *p = unix_path(name);
	struct stat st;
	int r = stat(p, &st);

	if (r != 0)
		fail_path(p);
	free(p);
	if (r != 0)
		return 0xffffffff;
	if (high != NULL)
		*high = (u64)st.st_blocks * 512 >> 32;
	last_error = 0;
	return st.st_blocks * 512;
}

static W u32
GetFileType(HANDLE h)
{
	int fd = fd_of(h);
	struct stat st;

	if (fd < 0)
		return 0;
	last_error = 0;
	if (fstat(fd, &st) != 0)
		return 0;
	return S_ISCHR(st.st_mode) ? 2 : S_ISFIFO(st.st_mode) ||
	    S_ISSOCK(st.st_mode) ? 3 : 1;
}

/* BY_HANDLE_FILE_INFORMATION is u32s, and so aligned to four. */
static void
put64(void *to, u64 v)
{
	memcpy(to, &v, 8);
}

static W BOOL
GetFileInformationByHandle(HANDLE h, u32 *out)
{
	int fd = fd_of(h);
	struct stat st;

	if (fd < 0)
		return 0;
	if (fstat(fd, &st) != 0)
		return fail_errno();
	out[0] = attributes_of(&st);
	put64(out + 1, filetime_of(&st.st_ctim));
	put64(out + 3, filetime_of(&st.st_atim));
	put64(out + 5, filetime_of(&st.st_mtim));
	out[7] = st.st_dev;
	out[8] = (u64)st.st_size >> 32;
	out[9] = st.st_size;
	out[10] = st.st_nlink;
	out[11] = (u64)st.st_ino >> 32;
	out[12] = st.st_ino;
	return 1;
}

static W BOOL
GetFileTime(HANDLE h, u64 *made, u64 *read_, u64 *written)
{
	int fd = fd_of(h);
	struct stat st;

	if (fd < 0)
		return 0;
	if (fstat(fd, &st) != 0)
		return fail_errno();
	if (made != NULL)
		put64(made, filetime_of(&st.st_ctim));
	if (read_ != NULL)
		put64(read_, filetime_of(&st.st_atim));
	if (written != NULL)
		put64(written, filetime_of(&st.st_mtim));
	return 1;
}

static W BOOL
SetFileTime(HANDLE h, const u64 *made, const u64 *read_, const u64 *written)
{
	int fd = fd_of(h);
	struct timespec t[2];

	if (fd < 0)
		return 0;
	timespec_of(read_, &t[0]);
	timespec_of(written, &t[1]);
	return futimens(fd, t) == 0 || fail_errno();
}

static BOOL
get_attributes(const char *name, struct stat *st)
{
	char *path = unix_path(name);
	BOOL ok = stat(path, st) == 0 || fail_path(path);

	free(path);
	return ok;
}

static W u32
GetFileAttributesA(const char *name)
{
	struct stat st;

	return get_attributes(name, &st) ? attributes_of(&st) : 0xffffffff;
}

W u32
GetFileAttributesW(const wc *name)
{
	NARROW(n, name);
	u32 a = GetFileAttributesA(n);

	free(n);
	return a;
}

static W BOOL
GetFileAttributesExA(const char *name, int level, u32 *out)
{
	struct stat st;

	if (!get_attributes(name, &st))
		return 0;
	out[0] = attributes_of(&st);
	put64(out + 1, filetime_of(&st.st_ctim));
	put64(out + 3, filetime_of(&st.st_atim));
	put64(out + 5, filetime_of(&st.st_mtim));
	out[7] = (u64)st.st_size >> 32;
	out[8] = st.st_size;
	return 1;
}

static W BOOL
GetFileAttributesExW(const wc *name, int level, u32 *out)
{
	NARROW(n, name);
	BOOL r = GetFileAttributesExA(n, level, out);

	free(n);
	return r;
}

static W BOOL
SetFileAttributesA(const char *name, u32 a)
{
	struct stat st;
	char *path = unix_path(name);
	mode_t mask;
	int r;

	if ((r = stat(path, &st)) == 0) {
		umask(mask = umask(0));
		r = chmod(path, a & ATTR_READONLY ? st.st_mode & 07555 :
		    (st.st_mode & 07777) | (0222 & ~mask));
	}
	free(path);
	return r == 0 || fail_errno();
}

static W BOOL
SetFileAttributesW(const wc *name, u32 a)
{
	NARROW(n, name);
	BOOL r = SetFileAttributesA(n, a);

	free(n);
	return r;
}

static W BOOL
DeleteFileA(const char *name)
{
	char *path = unix_path(name);
	struct stat st;
	BOOL ok;

	if (lstat(path, &st) == 0 && S_ISDIR(st.st_mode))
		ok = fail(ERROR_ACCESS_DENIED);
	else
		ok = unlink(path) == 0 || fail_path(path);
	free(path);
	return ok;
}

static W BOOL
CreateDirectoryA(const char *name, void *sa)
{
	char *path = unix_path(name);
	int r = mkdir(path, 0777);

	free(path);
	if (r != 0 && errno == ENOENT)
		return fail(3);			/* ERROR_PATH_NOT_FOUND */
	return r == 0 || fail_errno();
}

static W BOOL
RemoveDirectoryA(const char *name)
{
	char *path = unix_path(name);
	int r = rmdir(path);

	free(path);
	if (r != 0 && errno == ENOTDIR)
		return fail(267);		/* ERROR_DIRECTORY */
	return r == 0 || fail_errno();
}

#define WIDE1(name)							\
static W BOOL								\
name##W(const wc *w)							\
{									\
	NARROW(n, w);							\
	BOOL r = name##A(n);						\
									\
	free(n);							\
	return r;							\
}
WIDE1(DeleteFile)
WIDE1(RemoveDirectory)

static W BOOL
CreateDirectoryW(const wc *name, void *sa)
{
	NARROW(n, name);
	BOOL r = CreateDirectoryA(n, sa);

	free(n);
	return r;
}

static BOOL
copy_file(const char *from, const char *to, int only_new)
{
	struct stat st, over;
	char buf[32768];
	ssize_t n = 0;
	int in, out = -1, e;

	if ((in = open(from, O_RDONLY | O_CLOEXEC)) < 0)
		return fail_path(from);
	if (fstat(in, &st) == 0 && S_ISDIR(st.st_mode)) {
		close(in);
		return fail(ERROR_ACCESS_DENIED);
	}
	if (stat(to, &over) == 0 && over.st_dev == st.st_dev &&
	    over.st_ino == st.st_ino) {
		close(in);
		return fail(only_new ? ERROR_FILE_EXISTS : 32);	/* in use */
	}
	out = open(to, O_WRONLY | O_CREAT | O_CLOEXEC |
	    (only_new ? O_EXCL : O_TRUNC), st.st_mode & 0777);
	if (out < 0) {
		e = errno;
		close(in);
		return fail(e == EEXIST ? ERROR_FILE_EXISTS : win_error(e));
	}
	while ((n = read(in, buf, sizeof(buf))) > 0)
		if (write(out, buf, n) != n) {
			n = -1;
			break;
		}
	e = errno;
	close(in);
	if (n == 0) {
		struct timespec t[2] = { { 0, UTIME_OMIT }, st.st_mtim };

		(void)futimens(out, t);
	}
	close(out);
	return n == 0 || fail(win_error(e));
}

static BOOL
move_file(const char *a, const char *b, u32 flags)
{
	char *from = unix_path(a), *to = unix_path(b);
	struct stat st, now;
	BOOL r;

	if (lstat(from, &st) != 0)
		r = fail_path(from);
	else if (!(flags & 1) && lstat(to, &now) == 0 &&
	    (st.st_ino != now.st_ino || st.st_dev != now.st_dev))
		r = fail(ERROR_ALREADY_EXISTS);
	else if (rename(from, to) == 0)
		r = 1;
	else if (errno == EXDEV && (flags & 2) && S_ISREG(st.st_mode))
		r = copy_file(from, to, 0) &&
		    (unlink(from) == 0 || fail_errno());
	else
		r = fail_errno();
	free(from);
	free(to);
	return r;
}

static BOOL
move_wide(const wc *a, const wc *b, u32 flags)
{
	NARROW(x, a);
	NARROW(y, b);
	BOOL r = y != NULL ? move_file(x, y, flags) : fail(ERROR_NOT_SUPPORTED);

	free(x);
	free(y);
	return r;
}

static W BOOL MoveFileA(const char *a, const char *b)
{ return move_file(a, b, 2); }
static W BOOL MoveFileW(const wc *a, const wc *b)
{ return move_wide(a, b, 2); }
static W BOOL MoveFileExA(const char *a, const char *b, u32 f)
{ return b != NULL ? move_file(a, b, f) : fail(ERROR_NOT_SUPPORTED); }
static W BOOL MoveFileExW(const wc *a, const wc *b, u32 f)
{ return move_wide(a, b, f); }
static W BOOL MoveFileWithProgressW(const wc *a, const wc *b, void *f, void *p, u32 g)
{ return move_wide(a, b, g); }

static W BOOL
CopyFileA(const char *a, const char *b, BOOL only_new)
{
	char *from = unix_path(a), *to = unix_path(b);
	BOOL r = copy_file(from, to, only_new);

	free(from);
	free(to);
	return r;
}

static W BOOL
CopyFileW(const wc *a, const wc *b, BOOL only_new)
{
	NARROW(x, a);
	NARROW(y, b);
	BOOL r = CopyFileA(x, y, only_new);

	free(x);
	free(y);
	return r;
}

static W BOOL
CreateHardLinkW(const wc *new, const wc *old, void *sa)
{
	NARROW(x, old);
	NARROW(y, new);
	char *from = unix_path(x), *to = unix_path(y);
	int r = link(from, to);

	free(x), free(y), free(from), free(to);
	return r == 0 || fail_errno();
}

/*
 * The rule for functions that return a string: its length without the null,
 * or the room it needs with one.
 */
static u32
give(const char *s, char *buf, u32 room)
{
	size_t n = strlen(s);

	if (n + 1 > room)
		return n + 1;
	memcpy(buf, s, n + 1);
	return n;
}

static u32
give16(const char *s, wc *buf, u32 room)
{
	size_t len = strlen(s) + 1, n = to16(s, len, NULL, 0);

	if (n > room)
		return n;
	to16(s, len, buf, room);
	return n - 1;
}

static W u32
GetCurrentDirectoryA(u32 room, char *buf)
{
	char *p = full_path(".");
	u32 r = give(p, buf, room);

	free(p);
	return r;
}

static W u32
GetCurrentDirectoryW(u32 room, wc *buf)
{
	char *p = full_path(".");
	u32 r = give16(p, buf, room);

	free(p);
	return r;
}

static W BOOL
SetCurrentDirectoryA(const char *name)
{
	char *path = unix_path(name);
	int r = chdir(path);

	free(path);
	return r == 0 || fail_errno();
}
WIDE1(SetCurrentDirectory)

static W u32
GetFullPathNameA(const char *name, u32 room, char *buf, char **part)
{
	char *p, *slash;
	u32 r;

	if (*name == '\0') {
		last_error = ERROR_INVALID_NAME;
		return 0;
	}
	p = full_path(name);
	r = give(p, buf, room);
	if (r < room && part != NULL) {
		slash = strrchr(buf, '\\');
		*part = slash != NULL && slash[1] != '\0' ? slash + 1 : NULL;
	}
	free(p);
	return r;
}

static W u32
GetFullPathNameW(const wc *name, u32 room, wc *buf, wc **part)
{
	NARROW(n, name);
	char *p;
	u32 r, i;

	if (*n == '\0') {
		free(n);
		last_error = ERROR_INVALID_NAME;
		return 0;
	}
	p = full_path(n);
	r = give16(p, buf, room);
	if (r < room && part != NULL) {
		for (i = r; i > 0 && buf[i - 1] != '\\'; i--)
			;
		*part = i > 0 && i < r ? buf + i : NULL;
	}
	free(p);
	free(n);
	return r;
}

/* Names have no short form here: the long and the short one are the same. */
static W u32
GetLongPathNameW(const wc *name, wc *buf, u32 room)
{
	NARROW(n, name);
	u32 r = GetFileAttributesA(n) != 0xffffffff ? give16(n, buf, room) : 0;

	free(n);
	return r;
}

/* The volume with the file's name: \\?\C:\... */
static char *
final_path(HANDLE h, u32 flags)
{
	struct object *o = object_of(h, H_FILE);
	char *path, *real, *win, *out;

	if (o == NULL)
		return NULL;
	if (o->name == NULL || (flags & 7) != 0) {
		fail(ERROR_NOT_SUPPORTED);
		return NULL;
	}
	path = unix_path(o->name);
	real = realpath(path, NULL);
	free(path);
	if (real == NULL) {
		fail_errno();
		return NULL;
	}
	win = win_path(real);
	free(real);
	if (asprintf(&out, "\\\\?\\%s", win) < 0)
		die("out of memory");
	free(win);
	return out;
}

static W u32
GetFinalPathNameByHandleA(HANDLE h, char *buf, u32 room, u32 flags)
{
	char *p = final_path(h, flags);
	u32 r = p != NULL ? give(p, buf, room) : 0;

	free(p);
	return r;
}

static W u32
GetFinalPathNameByHandleW(HANDLE h, wc *buf, u32 room, u32 flags)
{
	char *p = final_path(h, flags);
	u32 r = p != NULL ? give16(p, buf, room) : 0;

	free(p);
	return r;
}

static const char *
temp_dir(void)
{
	static __thread char buf[PATH_MAX];
	const char *t = get_env("TMP");
	char *p = full_path(t != NULL ? t : "C:\\tmp");

	snprintf(buf, sizeof(buf), "%s%s", p,
	    p[strlen(p) - 1] == '\\' ? "" : "\\");
	free(p);
	return buf;
}

static W u32 GetTempPathA(u32 room, char *buf)
{ return give(temp_dir(), buf, room); }
static W u32 GetTempPathW(u32 room, wc *buf)
{ return give16(temp_dir(), buf, room); }

static char *
temp_file(const char *dir, const char *prefix, u32 number, u32 *used)
{
	static u32 seed;
	char *name, *path;
	int fd, tries;

	for (tries = 0; tries < 1000; tries++) {
		*used = number != 0 ? number & 0xffff :
		    ((arc4random() + seed++) & 0xffff) | 1;
		if (asprintf(&name, "%s\\%.3s%x.tmp", dir, prefix, *used) < 0)
			die("out of memory");
		if (number != 0)
			return name;
		path = unix_path(name);
		fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0600);
		free(path);
		if (fd >= 0) {
			close(fd);
			return name;
		}
		free(name);
		if (errno != EEXIST)
			break;
	}
	fail_errno();
	return NULL;
}

static W u32
GetTempFileNameA(const char *dir, const char *prefix, u32 number, char *buf)
{
	u32 used;
	char *name = temp_file(dir, prefix, number, &used);

	if (name == NULL)
		return 0;
	give(name, buf, 260);
	free(name);
	return used;
}

static W u32
GetTempFileNameW(const wc *dir, const wc *prefix, u32 number, wc *buf)
{
	NARROW(d, dir);
	NARROW(p, prefix);
	u32 used;
	char *name = temp_file(d, p, number, &used);

	free(d);
	free(p);
	if (name == NULL)
		return 0;
	give16(name, buf, 260);
	free(name);
	return used;
}

static W BOOL
GetDiskFreeSpaceExA(const char *dir, u64 *mine, u64 *total, u64 *left)
{
	char *path = unix_path(dir != NULL ? dir : ".");
	struct statvfs v;
	int r = statvfs(path, &v);

	free(path);
	if (r != 0)
		return fail_errno();
	if (mine != NULL)
		*mine = (u64)v.f_bavail * v.f_frsize;
	if (total != NULL)
		*total = (u64)v.f_blocks * v.f_frsize;
	if (left != NULL)
		*left = (u64)v.f_bfree * v.f_frsize;
	return 1;
}

static W BOOL
GetDiskFreeSpaceExW(const wc *dir, u64 *mine, u64 *total, u64 *left)
{
	NARROW(d, dir);
	BOOL r = GetDiskFreeSpaceExA(d, mine, total, left);

	free(d);
	return r;
}

static W BOOL
GetDiskFreeSpaceW(const wc *dir, u32 *per_cluster, u32 *per_sector,
    u32 *left, u32 *total)
{
	u64 mine, all;

	if (!GetDiskFreeSpaceExW(dir, &mine, &all, NULL))
		return 0;
	*per_cluster = 8;
	*per_sector = 512;
	*left = mine / 4096;
	*total = all / 4096;
	return 1;
}

static W u32 GetLogicalDrives(void) { return 1 << 2; }

static W u32
GetLogicalDriveStringsW(u32 room, wc *buf)
{
	static const wc c[] = { 'C', ':', '\\', 0, 0 };

	if (room < 5)
		return 5;
	memcpy(buf, c, sizeof(c));
	return 4;
}

static W u32
GetDriveTypeA(const char *root)
{
	return root == NULL || root[0] == '\\' || root[0] == '/' ||
	    ((root[0] | 32) == 'c' && root[1] == ':') ? 3 : 1;
}

static W u32
GetDriveTypeW(const wc *root)
{
	NARROW(n, root);
	u32 r = GetDriveTypeA(n);

	free(n);
	return r;
}

static W BOOL
GetVolumeInformationA(const char *root, char *name, u32 name_room,
    u32 *serial, u32 *longest, u32 *flags, char *fs, u32 fs_room)
{
	if (name != NULL && name_room > 0)
		name[0] = '\0';
	if (serial != NULL)
		*serial = 0;
	if (longest != NULL)
		*longest = NAME_MAX;
	if (flags != NULL)
		*flags = 7;	/* case kept and minded, Unicode names */
	if (fs != NULL)
		give("MFS", fs, fs_room);
	return 1;
}

static W BOOL
GetVolumeInformationW(const wc *root, wc *name, u32 name_room,
    u32 *serial, u32 *longest, u32 *flags, wc *fs, u32 fs_room)
{
	if (name != NULL && name_room > 0)
		name[0] = 0;
	if (fs != NULL)
		give16("MFS", fs, fs_room);
	return GetVolumeInformationA(NULL, NULL, 0, serial, longest, flags,
	    NULL, 0);
}

static W BOOL
CreatePipe(HANDLE *rd, HANDLE *wr, const u32 *sa, u32 size)
{
	struct object *o;
	int fd[2], i;

	if (pipe2(fd, O_CLOEXEC) != 0)
		return fail_errno();
	for (i = 0; i < 2; i++) {
		o = new_object(H_FILE);
		o->fd = fd[i];
		o->inherit = sa != NULL && sa[4];
		*(i == 0 ? rd : wr) = new_handle(o);
	}
	return 1;
}

static W BOOL
PeekNamedPipe(HANDLE h, void *buf, u32 room, u32 *got, u32 *ready, u32 *left)
{
	int fd = fd_of(h), n = 0;
	struct pollfd p = { fd, POLLIN, 0 };

	if (fd < 0)
		return 0;
	if (buf != NULL && room > 0)
		unsupported("PeekNamedPipe with a buffer");
	if (poll(&p, 1, 0) > 0) {
		if (ioctl(fd, FIONREAD, &n) != 0 || n <= 0)
			n = p.revents & POLLIN ? 1 : 0;
		if (n == 0)
			return fail(ERROR_BROKEN_PIPE);
	}
	if (got != NULL)
		*got = 0;
	if (ready != NULL)
		*ready = n;
	if (left != NULL)
		*left = 0;
	return 1;
}

static W BOOL
DuplicateHandle(HANDLE from, HANDLE h, HANDLE to, HANDLE *out, u32 access,
    BOOL inherit, u32 options)
{
	struct object *o, *n;
	LOCKED;

	if (from != INVALID || (to != INVALID && to != NULL))
		return fail(ERROR_NOT_SUPPORTED);
	if (h == INVALID) {
		*out = h;
		return 1;
	}
	if ((o = object_of(h, 0)) == NULL)
		return 0;
	if (out != NULL) {
		if (o->kind == H_FILE) {
			n = new_object(H_FILE);
			n->append = o->append;
			n->fd = fcntl(o->fd, F_DUPFD_CLOEXEC, 3);
			if (n->fd < 0) {
				free(n);
				return fail_errno();
			}
			n->inherit = inherit;
			o = n;
		}
		*out = new_handle(o);
	}
	if (options & 1)
		close_handle(h);
	return 1;
}

static W BOOL
SetHandleInformation(HANDLE h, u32 mask, u32 flags)
{
	struct object *o = object_of(h, 0);

	if (o == NULL)
		return 0;
	if (mask & 1)
		o->inherit = flags & 1;
	return 1;
}

static W BOOL
GetHandleInformation(HANDLE h, u32 *flags)
{
	struct object *o = object_of(h, 0);

	if (o == NULL)
		return 0;
	*flags = o->inherit;
	return 1;
}

/*
 * A view of a file is a copy, written back when it is unmapped: the system
 * maps files for writing only from memfd_create().  Two views of one file do
 * not see each other, which a program with one thread seldom notices.
 */
static struct view {
	struct view *next;
	u8 *addr;
	u64 size, off;
	int fd;
} *views;

static HANDLE
file_mapping(HANDLE h, const u32 *sa, u32 high, u32 low)
{
	u64 size = (u64)high << 32 | low;
	struct object *o;
	struct stat st;
	int fd = -1;

	if (h != INVALID) {
		if ((fd = fd_of(h)) < 0)
			return NULL;
		if (fstat(fd, &st) != 0)
			return fail_errno(), NULL;
		if (size == 0)
			size = st.st_size;
		else if (size > (u64)st.st_size && ftruncate(fd, size) != 0)
			return fail_errno(), NULL;
		if (size == 0)
			return fail(1006), NULL;	/* ERROR_FILE_INVALID */
		if ((fd = fcntl(fd, F_DUPFD_CLOEXEC, 3)) < 0)
			return fail_errno(), NULL;
	} else if (size == 0)
		return fail(ERROR_INVALID_PARAMETER), NULL;
	else if ((fd = memfd_create("winrun", MFD_CLOEXEC)) < 0 ||
	    ftruncate(fd, size) != 0) {
		fail_errno();
		if (fd >= 0)
			close(fd);
		return NULL;
	}
	o = new_object(H_MAPPING);
	o->fd = fd;
	o->shared = h == INVALID;
	o->inherit = sa != NULL && sa[4];
	o->size = size;
	last_error = 0;
	return new_handle(o);
}

static W HANDLE CreateFileMappingA(HANDLE h, const u32 *sa, u32 p, u32 hi, u32 lo, const char *name)
{ return file_mapping(h, sa, hi, lo); }
static W HANDLE CreateFileMappingW(HANDLE h, const u32 *sa, u32 p, u32 hi, u32 lo, const wc *name)
{ return file_mapping(h, sa, hi, lo); }

static W void *
MapViewOfFile(HANDLE h, u32 access, u32 high, u32 low, u64 size)
{
	struct object *o = object_of(h, H_MAPPING);
	u64 off = (u64)high << 32 | low, done;
	struct view *v;
	ssize_t r;

	if (o == NULL)
		return NULL;
	if (off > o->size || size > o->size - off || (off & 0xffff) != 0)
		return fail(ERROR_INVALID_PARAMETER), NULL;
	if (size == 0)
		size = o->size - off;
	if ((v = calloc(1, sizeof(*v))) == NULL)
		die("out of memory");
	v->addr = o->shared ?
	    mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, o->fd, off) :
	    mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON,
	    -1, 0);
	if (v->addr == MAP_FAILED) {
		free(v);
		return fail(ERROR_NOT_ENOUGH_MEMORY), NULL;
	}
	v->size = size;
	v->off = off;
	v->fd = -1;
	for (done = 0; !o->shared && done < size; done += r)
		if ((r = pread(o->fd, v->addr + done, size - done,
		    off + done)) <= 0)
			break;
	if (!o->shared && (access & 2))
		v->fd = fcntl(o->fd, F_DUPFD_CLOEXEC, 3);
	v->next = views;
	views = v;
	return v->addr;
}

/* With an address of the caller's choice: only where it has none. */
static W void *
MapViewOfFileEx(HANDLE h, u32 access, u32 high, u32 low, u64 size, void *where)
{
	if (where != NULL) {
		fail(ERROR_INVALID_ADDRESS);
		return NULL;
	}
	return MapViewOfFile(h, access, high, low, size);
}

static W BOOL
FlushViewOfFile(const void *addr, u64 size)
{
	struct view *v;

	for (v = views; v != NULL; v = v->next)
		if ((const u8 *)addr >= v->addr &&
		    (const u8 *)addr < v->addr + v->size)
			return v->fd < 0 || pwrite(v->fd, v->addr, v->size,
			    v->off) == (ssize_t)v->size || fail_errno();
	return fail(ERROR_INVALID_ADDRESS);
}

/* The program ends: what it wrote to its views goes to the files. */
void
flush_views(void)
{
	struct view *v;

	for (v = views; v != NULL; v = v->next)
		if (v->fd >= 0)
			(void)pwrite(v->fd, v->addr, v->size, v->off);
}

static W BOOL
UnmapViewOfFile(const void *addr)
{
	struct view **p, *v;
	BOOL r;

	for (p = &views; (v = *p) != NULL; p = &v->next)
		if (v->addr == addr) {
			r = FlushViewOfFile(addr, 0);
			munmap(v->addr, v->size);
			if (v->fd >= 0)
				close(v->fd);
			*p = v->next;
			free(v);
			return r;
		}
	return fail(ERROR_INVALID_ADDRESS);
}

/* WIN32_FIND_DATA: 11 u32s, then the name and its short form. */
static BOOL
find_data(struct finder *f, u32 *out, int wide)
{
	struct stat st;
	const char *name = find_next(f, &st);

	if (name == NULL)
		return fail(ERROR_NO_MORE_FILES);
	memset(out, 0, 44);
	out[0] = attributes_of(&st);
	put64(out + 1, filetime_of(&st.st_ctim));
	put64(out + 3, filetime_of(&st.st_atim));
	put64(out + 5, filetime_of(&st.st_mtim));
	out[7] = (u64)st.st_size >> 32;
	out[8] = st.st_size;
	if (wide) {
		to16(name, strlen(name) + 1, (wc *)(out + 11), 260);
		((wc *)(out + 11))[260] = 0;
	} else {
		strlcpy((char *)(out + 11), name, 260);
		((char *)(out + 11))[260] = '\0';
	}
	return 1;
}

/* No volume exposes the Windows change journal or directory watches. */
static W HANDLE
FindFirstChangeNotificationW(const wc *dir, BOOL subtree, u32 filter)
{
	u32 attrs = GetFileAttributesW(dir);

	if (attrs == ~0u)
		return INVALID;
	return fail((attrs & 16) ? ERROR_NOT_SUPPORTED : 267), INVALID;
}

static HANDLE
find_first(const char *pattern, void *out, int wide)
{
	struct finder *f = find_open(pattern);
	struct object *o;

	if (f == NULL)
		return INVALID;
	if (!find_data(f, out, wide)) {
		find_close(f);
		last_error = ERROR_FILE_NOT_FOUND;
		return INVALID;
	}
	o = new_object(H_FIND);
	o->find = f;
	return new_handle(o);
}

static W HANDLE FindFirstFileA(const char *p, void *out)
{ return find_first(p, out, 0); }
static W HANDLE FindFirstFileExA(const char *p, int level, void *out, int op, void *s, u32 f)
{ return find_first(p, out, 0); }

static W HANDLE
FindFirstFileW(const wc *p, void *out)
{
	NARROW(n, p);
	HANDLE h = find_first(n, out, 1);

	free(n);
	return h;
}
static W HANDLE FindFirstFileExW(const wc *p, int level, void *out, int op, void *s, u32 f)
{ return FindFirstFileW(p, out); }

static BOOL
find_another(HANDLE h, void *out, int wide)
{
	struct object *o = object_of(h, H_FIND);

	return o != NULL && find_data(o->find, out, wide);
}

static W BOOL FindNextFileA(HANDLE h, void *out)
{ return find_another(h, out, 0); }
static W BOOL FindNextFileW(HANDLE h, void *out)
{ return find_another(h, out, 1); }
static W BOOL FindClose(HANDLE h)
{ return object_of(h, H_FIND) != NULL && close_handle(h); }
static W HANDLE FindFirstStreamW(const wc *p, int level, void *out, u32 f)
{ last_error = 38; return INVALID; }

static W BOOL AreFileApisANSI(void) { return 1; }
static W void SetFileApisToOEM(void) { }
static W BOOL LockFile(HANDLE h, u32 a, u32 b, u32 c, u32 d) { return 1; }
static W BOOL LockFileEx(HANDLE h, u32 f, u32 r, u32 a, u32 b, void *o) { return 1; }
static W BOOL UnlockFileEx(HANDLE h, u32 r, u32 a, u32 b, void *o) { return 1; }

static W BOOL
SearchPathOf(const char *path, const char *name, const char *ext, u32 room,
    char *buf, char **part, u32 *len)
{
	char *full, *u, *win;

	if (asprintf(&full, "%s%s", name, ext != NULL &&
	    strchr(name, '.') == NULL ? ext : "") < 0)
		die("out of memory");
	u = search_file(full, path, 0);
	free(full);
	if (u == NULL) {
		*len = 0;
		return fail(ERROR_FILE_NOT_FOUND);
	}
	win = *u == '/' ? win_path(u) : full_path(u);
	*len = give(win, buf, room);
	if (*len < room && part != NULL)
		*part = strrchr(buf, '\\') + 1;
	free(u);
	free(win);
	return 1;
}

static W u32
SearchPathA(const char *path, const char *name, const char *ext, u32 room,
    char *buf, char **part)
{
	u32 len;

	SearchPathOf(path, name, ext, room, buf, part, &len);
	return len;
}

static W u32
SearchPathW(const wc *path, const wc *name, const wc *ext, u32 room,
    wc *buf, wc **part)
{
	char *dirs = dup8(path), *n = dup8(name), *suffix = dup8(ext);
	char *full, *u, *win, *base = n;
	u32 len, i;

	for (i = 0; n[i]; i++)
		if (n[i] == '\\' || n[i] == '/')
			base = n + i + 1;
	if (asprintf(&full, "%s%s", n, suffix && !strchr(base, '.') ? suffix : "") < 0)
		die("out of memory");
	u = search_file(full, dirs, 0);
	free(full);
	free(dirs);
	free(n);
	free(suffix);
	if (!u)
		return fail(ERROR_FILE_NOT_FOUND);
	win = *u == '/' ? win_path(u) : full_path(u);
	len = give16(win, buf, room);
	if (part && len < room) {
		for (i = len; i && buf[i - 1] != '\\'; i--)
			;
		*part = buf + i;
	}
	free(u);
	free(win);
	return len;
}

static char *
trim(char *s)
{
	size_t n;

	s += strspn(s, " \t");
	n = strlen(s);
	while (n && strchr(" \t\r\n", s[n - 1]))
		s[--n] = 0;
	return s;
}

static u32
profile(const wc *file, const wc *section, const wc *key, int fallback,
    wc *out, u32 room)
{
	char *s, *path, *line = NULL, *group = dup8(section), *name = dup8(key);
	size_t cap = 0, n;
	u32 used = out && name ? fallback : 0, result = fallback;
	FILE *f;
	int active = 0;

	s = dup8(file);
	path = unix_path(s ? s : "win.ini");
	free(s);
	f = fopen(path, "r");
	free(path);
	while (f && getline(&line, &cap, f) >= 0) {
		char *p = trim(line), *end;

		if (*p == '[' && (end = strchr(p, ']')) != NULL) {
			*end = 0;
			p = trim(p + 1);
			active = group && !strcasecmp(group, p);
			if (group || !out || !*p)
				continue;
		} else if (active && *p != ';' && (end = strchr(p, '='))) {
			*end = 0;
			p = trim(p);
			if (name) {
				if (strcasecmp(p, name))
					continue;
				p = trim(end + 1);
				if (out) {
					n = to16(p, strlen(p) + 1, out, room);
					used = MIN(n - 1, room - 1);
				} else if (*p)
					result = strtol(p, NULL, 0);
				break;
			}
		} else
			continue;
		if (out && !name) {
			n = to16(p, strlen(p) + 1, out + used, room - 1 - used);
			if (n >= room - used) {
				used = room - 2;
				out[used] = 0;
				break;
			}
			used += n;
		}
	}
	if (f)
		fclose(f);
	free(line);
	free(group);
	free(name);
	if (out) {
		out[used] = 0;
		if (!name && used == room - 2)
			out[used + 1] = 0;
		return used;
	}
	return result;
}

static W u32
GetPrivateProfileIntW(const wc *section, const wc *key, int def, const wc *file)
{
	return profile(file, section, key, def, NULL, 0);
}

static W u32
GetPrivateProfileSectionNamesW(wc *out, u32 room, const wc *file)
{
	if (!out || room < 2)
		return 0;
	return profile(file, NULL, NULL, 0, out, room);
}

static W u32
GetPrivateProfileStringW(const wc *section, const wc *key, const wc *def,
    wc *out, u32 room, const wc *file)
{
	u32 n = 0;

	if (!out || !room)
		return 0;
	*out = 0;
	if (!section)
		return GetPrivateProfileSectionNamesW(out, room, file);
	if (room < 2)
		return 0;
	if (key && def) {
		n = MIN(room - 1, len16(def));
		while (n && def[n - 1] == ' ')
			n--;
		memcpy(out, def, n * 2);
		out[n] = 0;
	}
	return profile(file, section, key, n, out, room);
}

static W u32
GetProfileStringW(const wc *section, const wc *key, const wc *def, wc *out, u32 room)
{
	return GetPrivateProfileStringW(section, key, def, out, room, u"C:\\Windows\\win.ini");
}

/* No raw device handles. FSCTL_GET_COMPRESSION is meaningful on
 * regular files too, and the host file system stores them uncompressed. */
static W BOOL
DeviceIoControl(HANDLE h, u32 code, void *in, u32 n, void *out, u32 len,
    u32 *returned, void *over)
{
	int fd = fd_of(h);
	struct stat st;

	if (returned)
		*returned = 0;
	if (fd < 0)
		return fail(ERROR_INVALID_HANDLE);
	if (code != 0x9003c || fstat(fd, &st) || !S_ISREG(st.st_mode))
		return fail(1);		/* ERROR_INVALID_FUNCTION */
	if (!out || len < 2)
		return fail(ERROR_INSUFFICIENT_BUFFER);
	FIELD(u16, out, 0) = 0;
	if (returned)
		*returned = 2;
	return 1;
}

const struct export file_exports[] = {
	F(DeviceIoControl),
	F(GetProfileStringW), F(GetPrivateProfileStringW), F(GetPrivateProfileIntW), F(GetPrivateProfileSectionNamesW),
	F(CreateFileA), F(CreateFileW), F(ReadFile), F(WriteFile),
	F(CloseHandle), F(SetFilePointer), F(SetFilePointerEx),
	F(SetEndOfFile), F(FlushFileBuffers), F(GetFileSize),
	F(GetCompressedFileSizeA), F(GetFileSizeEx), F(GetFileType), F(GetFileInformationByHandle),
	F(GetFileTime), F(SetFileTime), F(GetFileAttributesA),
	F(GetFileAttributesW), F(GetFileAttributesExA),
	F(GetFileAttributesExW), F(SetFileAttributesA),
	F(SetFileAttributesW), F(DeleteFileA), F(DeleteFileW),
	F(CreateDirectoryA), F(CreateDirectoryW), F(RemoveDirectoryA),
	F(RemoveDirectoryW), F(MoveFileA), F(MoveFileW), F(MoveFileExA),
	F(MoveFileExW), F(MoveFileWithProgressW), F(CopyFileA), F(CopyFileW),
	F(CreateHardLinkW), F(GetCurrentDirectoryA), F(GetCurrentDirectoryW),
	F(SetCurrentDirectoryA), F(SetCurrentDirectoryW), F(GetFullPathNameA),
	F(GetFullPathNameW), F(GetLongPathNameW),
	{ "GetShortPathNameW", GetLongPathNameW },
	F(GetFinalPathNameByHandleA), F(GetFinalPathNameByHandleW), F(GetTempPathA), F(GetTempPathW),
	F(GetTempFileNameA), F(GetTempFileNameW), F(GetDiskFreeSpaceExA),
	F(GetDiskFreeSpaceExW), F(GetDiskFreeSpaceW), F(GetLogicalDrives),
	F(GetLogicalDriveStringsW), F(GetDriveTypeA), F(GetDriveTypeW),
	F(GetVolumeInformationA), F(GetVolumeInformationW), F(CreatePipe),
	F(PeekNamedPipe), F(DuplicateHandle), F(SetHandleInformation),
	F(GetHandleInformation), F(CreateFileMappingA), F(CreateFileMappingW),
	F(MapViewOfFile), F(MapViewOfFileEx), F(FlushViewOfFile), F(UnmapViewOfFile),
	F(FindFirstChangeNotificationW), F(FindFirstFileA), F(FindFirstFileW), F(FindFirstFileExA),
	F(FindFirstFileExW), F(FindNextFileA), F(FindNextFileW), F(FindClose),
	F(FindFirstStreamW), F(AreFileApisANSI), F(SetFileApisToOEM),
	F(LockFile), F(LockFileEx), F(UnlockFileEx),
	{ "UnlockFile", LockFile }, F(SearchPathA), F(SearchPathW),
	END
};

/* DbgHelp accepts a loaded module or a file mapped as data. */
static W void *
ImageNtHeader(u8 *base)
{
	struct view *v;
	struct module *m;
	u64 size = 0;
	u32 off;
	LOCKED;

	if ((m = module_at(base)) && m->base == base)
		size = m->size;
	for (v = views; v; v = v->next)
		if (v->addr == base)
			size = v->size;
	if (!base || size < 64 || FIELD(u16, base, 0) != 0x5a4d)
		return NULL;
	off = FIELD(u32, base, 0x3c);
	if (off > size - 24 || FIELD(u32, base, off) != 0x4550 ||
	    FIELD(u16, base, off + 20) > size - off - 24)
		return NULL;
	return base + off;
}

const struct export dbg_exports[] = { F(ImageNtHeader), END };
