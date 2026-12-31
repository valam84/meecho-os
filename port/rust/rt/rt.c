/*
 * What Rust's standard library asks of the system and MEECHO's libc has not
 * got: threads, before all.  Installed as libpthread.a in the Rust sysroot
 * (port/rust/sysroot.sh), so that std and the libc crate link unchanged.
 *
 * There is one thread, and this is honest about it: pthread_create() answers
 * ENOSYS, which std hands on as an error from thread::Builder::spawn().  A
 * mutex can then only be taken by its owner, and parking is a wait for an
 * unpark() that came first, or for time to pass.  The kernel has threads now
 * (<lwp.h>, <sys/futex.h>), but libc's malloc() and stdio are not yet safe to
 * use from two; a real libpthread brings both, and then this file goes.
 */
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/uio.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The mutex: the libc crate gives 48 bytes, all zero but for a magic. */
struct mutex {
	unsigned	magic;
	int		type;		/* 0 normal, 1 errorcheck, 2 recursive */
	unsigned	held;
};
struct mutexattr {
	unsigned	magic;
	int		type;
};
_Static_assert(sizeof(struct mutex) <= 48 && sizeof(struct mutexattr) <= 16,
    "the libc crate's pthread types are smaller");

int pthread_mutexattr_init(struct mutexattr *a)
{ a->type = 0; return 0; }
int pthread_mutexattr_destroy(struct mutexattr *a) { (void)a; return 0; }
int pthread_mutexattr_settype(struct mutexattr *a, int t)
{ a->type = t; return 0; }

int
pthread_mutex_init(struct mutex *m, const struct mutexattr *a)
{
	m->type = a != NULL ? a->type : 0;
	m->held = 0;
	return 0;
}

int
pthread_mutex_trylock(struct mutex *m)
{
	if (m->held && m->type != 2)
		return EBUSY;
	m->held++;
	return 0;
}

int
pthread_mutex_lock(struct mutex *m)
{
	/* The one thread waits for itself: say so rather than hang. */
	return pthread_mutex_trylock(m) == 0 ? 0 : EDEADLK;
}

int
pthread_mutex_unlock(struct mutex *m)
{
	if (m->held == 0)
		return EPERM;
	m->held--;
	return 0;
}

int
pthread_mutex_destroy(struct mutex *m)
{
	return m->held ? EBUSY : 0;
}

/* Threads. */
static int me;

void *pthread_self(void) { return &me; }
int pthread_create(void **t, const void *a, void *(*f)(void *), void *x)
{ (void)t; (void)a; (void)f; (void)x; return ENOSYS; }
int pthread_join(void *t, void **r) { (void)t; (void)r; return ESRCH; }
int pthread_detach(void *t) { (void)t; return ESRCH; }
int pthread_setname_np(void *t, const char *f, void *a)
{ (void)t; (void)f; (void)a; return 0; }
int pthread_getaffinity_np(void *t, size_t n, void *s)
{ (void)t; (void)n; (void)s; return 0; }

int pthread_attr_init(void *a) { (void)a; return 0; }
int pthread_attr_destroy(void *a) { (void)a; return 0; }
int pthread_attr_setstacksize(void *a, size_t n)
{ (void)a; (void)n; return 0; }
int pthread_attr_getguardsize(const void *a, size_t *n)
{ (void)a; *n = 0; return 0; }
int pthread_getattr_np(void *t, void *a) { (void)t; (void)a; return ENOSYS; }
int pthread_attr_getstack(const void *a, void **p, size_t *n)
{ (void)a; (void)p; (void)n; return ENOSYS; }

/* Thread-specific data.  Destructors run when the program returns. */
#define KEYS 128
static struct {
	int		used;
	const void	*value;
	void		(*dtor)(void *);
} keys[KEYS];

static void
run_dtors(void)
{
	void *v;
	int i, n, again = 1;

	for (n = 0; again && n < 4; n++) {
		again = 0;
		for (i = 0; i < KEYS; i++) {
			v = (void *)(uintptr_t)keys[i].value;
			if (!keys[i].used || v == NULL || !keys[i].dtor)
				continue;
			keys[i].value = NULL;
			keys[i].dtor(v);
			again = 1;
		}
	}
}

int
pthread_key_create(int *k, void (*dtor)(void *))
{
	static int registered;
	int i;

	for (i = 0; i < KEYS; i++) {
		if (keys[i].used)
			continue;
		if (!registered)
			registered = atexit(run_dtors) == 0;
		keys[i].used = 1;
		keys[i].value = NULL;
		keys[i].dtor = dtor;
		*k = i;
		return 0;
	}
	return EAGAIN;
}

int
pthread_key_delete(int k)
{
	if (k < 0 || k >= KEYS || !keys[k].used)
		return EINVAL;
	keys[k].used = 0;
	return 0;
}

int
pthread_setspecific(int k, const void *v)
{
	if (k < 0 || k >= KEYS || !keys[k].used)
		return EINVAL;
	keys[k].value = v;
	return 0;
}

void *
pthread_getspecific(int k)
{
	if (k < 0 || k >= KEYS || !keys[k].used)
		return NULL;
	return (void *)(uintptr_t)keys[k].value;
}

/* Parking. */
static volatile int token;

int
_lwp_unpark(int lwp, const void *hint)
{
	(void)lwp; (void)hint;
	token = 1;
	return 0;
}

int
___lwp_park60(clockid_t clk, int flags, struct timespec *ts, int unpark,
	const void *hint, const void *unparkhint)
{
	(void)clk; (void)flags; (void)unpark; (void)hint; (void)unparkhint;
	if (token) {
		token = 0;
		errno = EALREADY;
		return -1;
	}
	if (ts == NULL)
		pause();		/* only a signal can end it */
	else if (nanosleep(ts, NULL) == 0) {
		errno = ETIMEDOUT;
		return -1;
	}
	errno = EINTR;
	return -1;
}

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

/*
 * Condition variables: nobody is there to signal one, so waiting is waiting
 * for the time to pass, or for ever.  The clock is kept in the 40 bytes.
 */
int pthread_condattr_init(clockid_t *a) { *a = CLOCK_REALTIME; return 0; }
int pthread_condattr_destroy(clockid_t *a) { (void)a; return 0; }
int pthread_condattr_setclock(clockid_t *a, clockid_t c)
{ *a = c; return 0; }
int pthread_cond_init(clockid_t *c, const clockid_t *a)
{ *c = a != NULL ? *a : CLOCK_REALTIME; return 0; }
int pthread_cond_destroy(clockid_t *c) { (void)c; return 0; }
int pthread_cond_signal(clockid_t *c) { (void)c; return 0; }
int pthread_cond_broadcast(clockid_t *c) { (void)c; return 0; }

int
pthread_cond_wait(clockid_t *c, struct mutex *m)
{
	(void)c; (void)m;
	pause();
	return 0;
}

int
pthread_cond_timedwait(clockid_t *c, struct mutex *m,
	const struct timespec *until)
{
	(void)m;
	return clock_nanosleep(*c, 1, until, NULL) == 0 ? ETIMEDOUT : 0;
}

int __libc_thr_yield(void) { return 0; }

/* Not threads: calls libc has not got yet. */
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

/*
 * A set of one processor, for std::thread::available_parallelism(): however
 * many the machine has, one thread runs on one.
 */
static char one_cpu;
void *_cpuset_create(void) { return &one_cpu; }
void _cpuset_destroy(void *s) { (void)s; }
int _cpuset_isset(unsigned long i, const void *s)
{ (void)s; return i == 0 ? 1 : -1; }
size_t _cpuset_size(const void *s) { (void)s; return sizeof(one_cpu); }

/* No unwinder in a system whose panics abort: a backtrace is empty. */
int _Unwind_Backtrace(void *f, void *x) { (void)f; (void)x; return 5; }
uintptr_t _Unwind_GetIP(void *c) { (void)c; return 0; }
uintptr_t _Unwind_GetIPInfo(void *c, int *b)
{ (void)c; *b = 0; return 0; }
void *_Unwind_FindEnclosingFunction(void *p) { return p; }
uintptr_t _Unwind_GetCFA(void *c) { (void)c; return 0; }
