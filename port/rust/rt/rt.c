/*
 * What Rust's standard library asks of the system and MEECHO's libc has not
 * got.  Installed as librt.a in the Rust sysroot (port/rust/sysroot.sh), so
 * that std and the libc crate link unchanged.  Threads are not here any more:
 * they are the system's own, in libpthread.
 */
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/uio.h>

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

/* Answers an error number instead of setting errno. */
int
clock_nanosleep(clockid_t clk, int flags, const struct timespec *ts,
	struct timespec *left)
{
	struct timespec now, d;

	if (flags & 1) {		/* TIMER_ABSTIME */
		if (clock_gettime(clk, &now) != 0)
			return errno;
		d.tv_sec = ts->tv_sec - now.tv_sec;
		d.tv_nsec = ts->tv_nsec - now.tv_nsec;
		if (d.tv_nsec < 0) {
			d.tv_nsec += 1000000000;
			d.tv_sec--;
		}
		if (d.tv_sec < 0)
			return 0;
		return nanosleep(&d, NULL) == 0 ? 0 : errno;
	}
	return nanosleep(ts, left) == 0 ? 0 : errno;
}

/* Which processors a thread may run on is not for it to say. */
int pthread_getaffinity_np(void *t, size_t n, void *s)
{ (void)t; (void)n; (void)s; return ENOSYS; }

int
accept4(int s, struct sockaddr *a, socklen_t *n, int flags)
{
	int fd;

	if ((fd = accept(s, a, n)) < 0)
		return -1;
	if (flags & SOCK_CLOEXEC)
		(void)fcntl(fd, F_SETFD, FD_CLOEXEC);
	if (flags & SOCK_NONBLOCK)
		(void)fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	return fd;
}

int fdatasync(int fd) { return fsync(fd); }

/* Whether a name means the same without its directory's descriptor. */
static int
plain(int fd, const char *name)
{
	if (fd == AT_FDCWD || name[0] == '/')
		return 1;
	errno = ENOSYS;
	return 0;
}

int
linkat(int fd1, const char *a, int fd2, const char *b, int flags)
{
	(void)flags;
	return plain(fd1, a) && plain(fd2, b) ? link(a, b) : -1;
}

int
renameat(int fd1, const char *a, int fd2, const char *b)
{
	return plain(fd1, a) && plain(fd2, b) ? rename(a, b) : -1;
}

int
mkdirat(int fd, const char *a, mode_t mode)
{
	return plain(fd, a) ? mkdir(a, mode) : -1;
}

/* One buffer of the list: a short count is an answer callers must take. */
ssize_t
preadv(int fd, const struct iovec *v, int n, off_t off)
{
	while (n > 1 && v->iov_len == 0)
		v++, n--;
	return n > 0 ? pread(fd, v->iov_base, v->iov_len, off) : 0;
}

ssize_t
pwritev(int fd, const struct iovec *v, int n, off_t off)
{
	while (n > 1 && v->iov_len == 0)
		v++, n--;
	return n > 0 ? pwrite(fd, v->iov_base, v->iov_len, off) : 0;
}

/* No set of processors: std then asks sysctl(hw.ncpu). */
void *_cpuset_create(void) { return NULL; }
void _cpuset_destroy(void *s) { (void)s; }
int _cpuset_isset(unsigned long i, const void *s)
{ (void)i; (void)s; return -1; }
size_t _cpuset_size(const void *s) { (void)s; return 0; }

/* No unwinder in a system whose panics abort: a backtrace is empty. */
int _Unwind_Backtrace(void *f, void *x) { (void)f; (void)x; return 5; }
uintptr_t _Unwind_GetIP(void *c) { (void)c; return 0; }
uintptr_t _Unwind_GetIPInfo(void *c, int *b)
{ (void)c; *b = 0; return 0; }
void *_Unwind_FindEnclosingFunction(void *p) { return p; }
uintptr_t _Unwind_GetCFA(void *c) { (void)c; return 0; }
