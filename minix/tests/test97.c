/* Tests for threads of the kernel: _lwp_create(2) and its kin, __futex(2), and
 * what the rest of the system does with a process that has threads: files,
 * signals, fork, exec, wait and exit.
 *
 * libc is not thread safe yet.  So only the thread that runs a subtest calls
 * e(), and threads use nothing but system calls and their own memory.
 */
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/futex.h>
#include <sys/lwp.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <lwp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include "common.h"

#define ITERATIONS	2
#define STACK_SIZE	(64 * 1024)
#define MAX_THREADS	8

static char *stacks;		/* MAX_THREADS + 1 of them */
static volatile int go, done[MAX_THREADS + 1], err[MAX_THREADS + 1];
static volatile int counter, lock_word;
static int fds[2];
static __thread int tls_var = 5;

static void
msleep(int ms)
{
	struct timespec ts;

	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (ms % 1000) * 1000000;
	while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
		;
}

/*
 * Wait for a thread to say that it is about to block, and then a little for it
 * to do so.  How long the first takes is up to how busy the machine is.
 */
static void
arrived(volatile int *p)
{
	int i;

	for (i = 0; i < 2000 && *p == 0; i++)
		msleep(10);
	msleep(50);
}

/* Whether something is counting. */
static int
counting(void)
{
	int i, c = counter;

	for (i = 0; i < 2000 && counter == c; i++)
		msleep(10);
	return counter != c;
}

/* Start thread 'nr' in the given function, with 'nr' for an argument. */
static lwpid_t
thr(int nr, void (*func)(void *), int flags)
{
	ucontext_t uc;
	lwpid_t lid;

	memset(&uc, 0, sizeof(uc));
	done[nr] = err[nr] = 0;
	_lwp_makecontext(&uc, func, (void *)(intptr_t)nr, NULL,
	    stacks + nr * STACK_SIZE, STACK_SIZE);
	if (_lwp_create(&uc, flags, &lid) != 0)
		return -1;
	return lid;
}

static void
join(lwpid_t lid)
{
	lwpid_t gone = 0;

	if (_lwp_wait(lid, &gone) != 0) e(900);
	if (gone != lid) e(901);
}

/* Wait until *p is no longer 'was'. */
static void
fwait(volatile int *p, int was)
{

	while (*p == was)
		(void)__futex(p, FUTEX_WAIT_PRIVATE, was, NULL, NULL, 0, 0);
}

static void
fset(volatile int *p, int val)
{

	*p = val;
	(void)__futex(p, FUTEX_WAKE_PRIVATE, 0x7fffffff, NULL, NULL, 0, 0);
}

/* The mutex of Drepper's "Futexes are tricky". */
static void
lk_lock(volatile int *m)
{
	int c;

	if ((c = __sync_val_compare_and_swap(m, 0, 1)) == 0)
		return;
	if (c != 2)
		c = __sync_lock_test_and_set(m, 2);
	while (c != 0) {
		(void)__futex(m, FUTEX_WAIT_PRIVATE, 2, NULL, NULL, 0, 0);
		c = __sync_lock_test_and_set(m, 2);
	}
}

static void
lk_unlock(volatile int *m)
{

	if (__sync_fetch_and_sub(m, 1) != 1) {
		*m = 0;
		__sync_synchronize();
		(void)__futex(m, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0, 0);
	}
}

static long
elapsed_ms(const struct timespec *t0)
{
	struct timespec t1;

	(void)clock_gettime(CLOCK_MONOTONIC, &t1);
	return (t1.tv_sec - t0->tv_sec) * 1000 +
	    (t1.tv_nsec - t0->tv_nsec) / 1000000;
}

/*
 * Run 'func' in a child process and return its status.  The process of the
 * test itself is a single thread whenever this is called, so the child may
 * use stdio.
 */
static int
in_child(void (*func)(void))
{
	pid_t pid;
	int status = -1;

	if ((pid = fork()) == -1) e(910);
	if (pid == 0) {
		errct = 0;
		func();
		_exit(errct != 0);
	}
	if (waitpid(pid, &status, 0) != pid) e(911);
	return status;
}

/*---------------------------------------------------------------------------*
 * 1: ids, arguments, errno, joining and detaching.
 *---------------------------------------------------------------------------*/
static volatile lwpid_t self[MAX_THREADS + 1];
static volatile pid_t pids[MAX_THREADS + 1];

static void
t1_thread(void *arg)
{
	int nr = (intptr_t)arg;

	self[nr] = _lwp_self();
	pids[nr] = getpid();
	errno = 1000 + nr;
	msleep(20 * nr);
	if (errno != 1000 + nr) err[nr] = 1;
	if (close(-1) != -1 || errno != EBADF) err[nr] = 2;
	done[nr] = 1;
	/* Returning is one way to end. */
}

static void
t1_exit(void *arg)
{

	fwait(&go, 0);
	(void)_lwp_exit();
	done[(intptr_t)arg] = 1;	/* not reached */
}

static void
test97a(void)
{
	lwpid_t lid[MAX_THREADS + 1], me, gone;
	ucontext_t uc;
	int i, j, n;

	subtest = 1;

	me = _lwp_self();
	if (me <= 0) e(1);

	errno = 77;
	for (i = 1; i <= 4; i++)
		if ((lid[i] = thr(i, t1_thread, 0)) <= 0) e(2);
	if (errno != 77) e(3);
	/* Any of them, in whatever order. */
	for (n = 0, i = 1; i <= 4; i++) {
		if (_lwp_wait(0, &gone) != 0) e(4);
		for (j = 1; j <= 4; j++)
			if (lid[j] == gone)
				n |= 1 << j;
	}
	if (n != 0x1e) e(5);
	for (i = 1; i <= 4; i++) {
		if (!done[i]) e(6);
		if (err[i]) e(7);
		if (self[i] != lid[i]) e(8);
		if (self[i] == me) e(9);
		if (pids[i] != getpid()) e(10);
		for (j = 1; j < i; j++)
			if (lid[i] == lid[j]) e(11);
	}

	/* Nobody left. */
	if (_lwp_wait(0, &gone) != -1 || errno != ESRCH) e(12);
	if (_lwp_wait(lid[1], &gone) != -1 || errno != ESRCH) e(13);
	if (_lwp_wait(me, &gone) != -1 || errno != EDEADLK) e(14);
	if (_lwp_detach(lid[1]) != -1 || errno != ESRCH) e(15);
	if (_lwp_kill(lid[1], 0) != -1 || errno != ESRCH) e(16);
	if (_lwp_kill(me, 0) != 0) e(17);
	if (_lwp_kill(me, 1000) != -1 || errno != EINVAL) e(18);

	/* A detached thread cannot be waited for, however it became one. */
	go = 0;
	if ((lid[1] = thr(1, t1_exit, LWP_DETACHED)) <= 0) e(19);
	if ((lid[2] = thr(2, t1_exit, 0)) <= 0) e(20);
	if (_lwp_wait(lid[1], &gone) != -1 || errno != ESRCH) e(21);
	if (_lwp_detach(lid[2]) != 0) e(22);
	if (_lwp_detach(lid[2]) != -1 || errno != EINVAL) e(23);
	if (_lwp_wait(0, &gone) != -1 || errno != ESRCH) e(24);
	fset(&go, 1);
	for (i = 0; i < 100 && (_lwp_kill(lid[1], 0) == 0 ||
	    _lwp_kill(lid[2], 0) == 0); i++)
		msleep(10);
	if (i == 100) e(25);
	if (done[1] || done[2]) e(26);

	/* One that has ended already can still be detached. */
	go = 1;
	if ((lid[1] = thr(1, t1_exit, 0)) <= 0) e(27);
	msleep(50);
	if (_lwp_detach(lid[1]) != 0) e(28);
	if (_lwp_wait(lid[1], &gone) != -1 || errno != ESRCH) e(29);

	memset(&uc, 0, sizeof(uc));
	if (_lwp_create(&uc, LWP_SUSPENDED, &gone) != -1 || errno != EINVAL)
		e(30);
}

/*---------------------------------------------------------------------------*
 * 2: one thread waits for input while another computes.
 *---------------------------------------------------------------------------*/
static void
t2_reader(void *arg)
{
	int nr = (intptr_t)arg;
	char c = 0;

	done[nr] = 1;
	if (read(fds[0], &c, 1) != 1) err[nr] = 1;
	else if (c != 'x') err[nr] = 2;
	done[nr] = 2;
}

static void
t2_counter(void *arg)
{

	while (!go)
		counter++;
	done[(intptr_t)arg] = 1;
}

static void
test97b(void)
{
	lwpid_t l1, l2;

	subtest = 2;

	if (pipe(fds) != 0) e(1);
	go = counter = 0;
	if ((l1 = thr(1, t2_reader, 0)) <= 0) e(2);
	if ((l2 = thr(2, t2_counter, 0)) <= 0) e(3);

	/* Both, and this one, at the same time, however many CPUs. */
	arrived(&done[1]);
	if (done[1] != 1) e(4);
	if (!counting() || !counting()) e(5);
	if (done[1] != 1) e(6);

	if (write(fds[1], "x", 1) != 1) e(7);
	join(l1);
	if (done[1] != 2 || err[1]) e(8);
	/* The other one did not notice. */
	if (!counting()) e(9);
	go = 1;
	join(l2);
	if (done[2] != 1) e(10);
	(void)close(fds[0]);
	(void)close(fds[1]);
}

/*---------------------------------------------------------------------------*
 * 3: futexes.
 *---------------------------------------------------------------------------*/
static volatile int word;

static void
t3_sleeper(void *arg)
{
	int nr = (intptr_t)arg;

	done[nr] = 1;
	if (__futex(&word, FUTEX_WAIT_BITSET_PRIVATE, 7, NULL, NULL, 0,
	    1 << nr) != 0)
		err[nr] = errno;
	done[nr] = 2;
}

static void
t3_locker(void *arg)
{
	int i;

	for (i = 0; i < 2000; i++) {
		lk_lock(&lock_word);
		counter = counter + 1;	/* not atomic, on purpose */
		if (i % 100 == 0)
			(void)getpid();	/* give the others a chance to block */
		lk_unlock(&lock_word);
	}
}

static void
test97c(void)
{
	struct timespec ts, t0;
	lwpid_t lid[MAX_THREADS + 1];
	long ms;
	int i;

	subtest = 3;

	word = 7;
	if (__futex(&word, FUTEX_WAIT_PRIVATE, 8, NULL, NULL, 0, 0) != -1 ||
	    errno != EAGAIN) e(1);
	if (__futex(&word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0, 0) != 0) e(2);
	if (__futex((int *)((char *)&word + 1), FUTEX_WAIT_PRIVATE, 8, NULL,
	    NULL, 0, 0) != -1 || errno != EINVAL) e(3);
	if (__futex((int *)8, FUTEX_WAIT_PRIVATE, 8, NULL, NULL, 0, 0) != -1 ||
	    errno != EFAULT) e(4);
	if (__futex(&word, 3 /*FUTEX_REQUEUE*/, 8, NULL, NULL, 0, 0) != -1 ||
	    errno != ENOSYS) e(5);

	/* A timeout is not early. */
	ts.tv_sec = 0;
	ts.tv_nsec = 100000000;
	(void)clock_gettime(CLOCK_MONOTONIC, &t0);
	if (__futex(&word, FUTEX_WAIT_PRIVATE, 7, &ts, NULL, 0, 0) != -1 ||
	    errno != ETIMEDOUT) e(6);
	if ((ms = elapsed_ms(&t0)) < 100 || ms > 1000) e(7);

	(void)clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec++;
	(void)clock_gettime(CLOCK_MONOTONIC, &t0);
	if (__futex(&word, FUTEX_WAIT_BITSET_PRIVATE | FUTEX_CLOCK_REALTIME, 7,
	    &ts, NULL, 0, FUTEX_BITSET_MATCH_ANY) != -1 || errno != ETIMEDOUT)
		e(8);
	if ((ms = elapsed_ms(&t0)) < 900 || ms > 2000) e(9);
	/* The same moment again: it has passed. */
	if (__futex(&word, FUTEX_WAIT_BITSET_PRIVATE | FUTEX_CLOCK_REALTIME, 7,
	    &ts, NULL, 0, FUTEX_BITSET_MATCH_ANY) != -1 || errno != ETIMEDOUT)
		e(10);
	ts.tv_nsec = 1000000000;
	if (__futex(&word, FUTEX_WAIT_PRIVATE, 7, &ts, NULL, 0, 0) != -1 ||
	    errno != EINVAL) e(11);

	/* Wake the ones meant, and no more than asked. */
	for (i = 1; i <= 4; i++)
		if ((lid[i] = thr(i, t3_sleeper, 0)) <= 0) e(12);
	for (i = 1; i <= 4; i++) {
		arrived(&done[i]);
		if (done[i] != 1) e(13);
	}
	if (__futex(&word, FUTEX_WAKE_BITSET_PRIVATE, 10, NULL, NULL, 0,
	    1 << 3) != 1) e(14);
	join(lid[3]);
	if (done[1] != 1 || done[2] != 1 || done[4] != 1) e(15);
	if (__futex(&word, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0, 0) != 1)
		e(16);
	for (i = 0; i < 2000 && done[1] != 2 && done[2] != 2 && done[4] != 2;
	    i++)
		msleep(10);
	msleep(50);
	if ((done[1] == 2) + (done[2] == 2) + (done[4] == 2) != 1) e(17);
	if (__futex(&word, FUTEX_WAKE_PRIVATE, 10, NULL, NULL, 0, 0) != 2)
		e(18);
	join(lid[1]);
	join(lid[2]);
	join(lid[4]);
	for (i = 1; i <= 4; i++)
		if (err[i]) e(19);

	/* What it is all for. */
	counter = lock_word = 0;
	for (i = 1; i <= MAX_THREADS; i++)
		if ((lid[i] = thr(i, t3_locker, 0)) <= 0) e(20);
	for (i = 1; i <= MAX_THREADS; i++)
		join(lid[i]);
	if (counter != MAX_THREADS * 2000) e(21);
	if (lock_word != 0) e(22);
}

/*---------------------------------------------------------------------------*
 * 4: files are the process's.
 *---------------------------------------------------------------------------*/
static volatile int shared_fd;

static void
t4_open(void *arg)
{
	int nr = (intptr_t)arg;

	shared_fd = open("t97_file", O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (shared_fd < 0) err[nr] = 1;
	if (write(shared_fd, "hello", 5) != 5) err[nr] = 2;
	if (mkdir("t97_dir", 0755) != 0) err[nr] = 3;
	if (chdir("t97_dir") != 0) err[nr] = 4;
	(void)umask(077);
	done[nr] = 1;
}

/* Threads that open and close: no two may get the same descriptor. */
static volatile int owner[64];

static void
t4_churn(void *arg)
{
	int i, fd, got, p[2], nr = (intptr_t)arg;

	for (i = 0; i < 100 && !err[nr]; i++) {
		if ((fd = open("t97_file", O_RDONLY)) < 0) {
			err[nr] = 1;
			break;
		}
		if (fd >= 64 || !__sync_bool_compare_and_swap(&owner[fd], 0,
		    nr)) err[nr] = 2;
		if (pipe(p) != 0) {
			err[nr] = 3;
			break;
		}
		if (p[0] >= 64 || p[1] >= 64 ||
		    !__sync_bool_compare_and_swap(&owner[p[0]], 0, nr) ||
		    !__sync_bool_compare_and_swap(&owner[p[1]], 0, nr))
			err[nr] = 4;
		if (write(p[1], &nr, sizeof(nr)) != sizeof(nr)) err[nr] = 5;
		got = 0;
		if (read(p[0], &got, sizeof(got)) != sizeof(got) || got != nr)
			err[nr] = 6;
		owner[fd] = owner[p[0]] = owner[p[1]] = 0;
		__sync_synchronize();
		if (close(p[0]) != 0) err[nr] = 7;
		if (close(p[1]) != 0) err[nr] = 8;
		if (close(fd) != 0) err[nr] = 9;
	}
}

static void
t4_read(void *arg)
{
	int nr = (intptr_t)arg;
	char c;
	ssize_t r;

	done[nr] = 1;
	r = read(fds[0], &c, 1);
	err[nr] = (r < 0) ? errno : (int)r;
	done[nr] = 2;
}

static void
t4_select(void *arg)
{
	int nr = (intptr_t)arg;
	fd_set set;

	FD_ZERO(&set);
	FD_SET(fds[0], &set);
	done[nr] = 1;
	err[nr] = select(fds[0] + 1, &set, NULL, NULL, NULL);
	done[nr] = 2;
}

static void
test97d(void)
{
	struct stat st;
	lwpid_t lid[MAX_THREADS + 1];
	char buf[8];
	int i, k;

	subtest = 4;

	(void)unlink("t97_file");
	(void)rmdir("t97_dir");
	if ((lid[1] = thr(1, t4_open, 0)) <= 0) e(1);
	join(lid[1]);
	if (!done[1] || err[1]) e(2);
	/* The descriptor, its offset, the directory and the umask. */
	if (lseek(shared_fd, 0, SEEK_CUR) != 5) e(3);
	if (lseek(shared_fd, 0, SEEK_SET) != 0) e(4);
	if (read(shared_fd, buf, sizeof(buf)) != 5) e(5);
	if (memcmp(buf, "hello", 5)) e(6);
	if (close(shared_fd) != 0) e(7);
	if (stat("../t97_file", &st) != 0) e(8);
	if (umask(022) != 077) e(9);
	if (chdir("..") != 0) e(10);
	if (rmdir("t97_dir") != 0) e(11);

	memset((void *)owner, 0, sizeof(owner));
	for (i = 1; i <= 6; i++)
		if ((lid[i] = thr(i, t4_churn, 0)) <= 0) e(12);
	for (i = 1; i <= 6; i++) {
		join(lid[i]);
		if (err[i]) {
			printf("thread %d: %d\n", i, err[i]);
			e(13);
		}
	}
	if (unlink("t97_file") != 0) e(14);

	/*
	 * Close a file that another thread is blocked on.  For the pipe, the
	 * reader goes on until the writers are gone; for a select, the closing
	 * is news.  Either way nothing gets lost: the end is waited for.
	 */
	for (k = 0; k < 2; k++) {
		if (k == 0) {
			if (pipe(fds) != 0) e(15);
		} else {
			if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0)
				e(16);
		}
		if ((lid[1] = thr(1, t4_read, 0)) <= 0) e(17);
		arrived(&done[1]);
		if (done[1] != 1) e(18);
		if (close(fds[0]) != 0) e(19);
		if (close(fds[1]) != 0) e(20);
		join(lid[1]);
		if (done[1] != 2) e(21);

		if (k == 0) {
			if (pipe(fds) != 0) e(22);
		} else {
			if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0)
				e(23);
		}
		if ((lid[1] = thr(1, t4_select, 0)) <= 0) e(24);
		arrived(&done[1]);
		if (done[1] != 1) e(25);
		if (close(fds[0]) != 0) e(26);
		if (close(fds[1]) != 0) e(27);
		join(lid[1]);
		if (done[1] != 2) e(28);
	}
	/* The numbers are free again. */
	if (pipe(fds) != 0) e(29);
	if (fds[0] >= 8 || fds[1] >= 8) e(30);
	(void)close(fds[0]);
	(void)close(fds[1]);
}

/*---------------------------------------------------------------------------*
 * 5: signals.
 *---------------------------------------------------------------------------*/
static volatile lwpid_t caught_by;
static volatile int caught;

static void
handler(int sig)
{

	(void)sig;
	caught_by = _lwp_self();
	__sync_fetch_and_add(&caught, 1);
}

static void
t5_read(void *arg)
{
	int nr = (intptr_t)arg;
	char c;

	done[nr] = 1;
	if (read(fds[0], &c, 1) != -1) err[nr] = 1;
	else if (errno != EINTR) err[nr] = 2;
	done[nr] = 2;
}

static void
t5_futex(void *arg)
{
	int nr = (intptr_t)arg;

	done[nr] = 1;
	if (__futex(&word, FUTEX_WAIT_PRIVATE, 7, NULL, NULL, 0, 0) != -1)
		err[nr] = 1;
	else if (errno != EINTR) err[nr] = 2;
	done[nr] = 2;
}

static void
t5_mask(void *arg)
{
	int nr = (intptr_t)arg;
	sigset_t set, old;

	sigemptyset(&set);
	sigaddset(&set, SIGUSR1);
	if (sigprocmask(SIG_BLOCK, &set, &old) != 0) err[nr] = 1;
	fset(&done[nr], 1);
	fwait(&go, 0);
	/* Sent to this thread while blocked. */
	if (sigpending(&set) != 0) err[nr] = 2;
	if (!sigismember(&set, SIGUSR1)) err[nr] = 3;
	if (caught != 0) err[nr] = 4;
	if (sigprocmask(SIG_SETMASK, &old, NULL) != 0) err[nr] = 5;
	if (caught != 1 || caught_by != _lwp_self()) err[nr] = 6;
}

static void
t5_pause(void *arg)
{
	int nr = (intptr_t)arg;
	sigset_t set;

	sigemptyset(&set);
	done[nr] = 1;
	if (sigsuspend(&set) != -1 || errno != EINTR) err[nr] = 1;
	done[nr] = 2;
}

static void
t5_spin(void *arg)
{

	(void)arg;
	for (;;)
		counter++;
}

static void
t5_kill_spinner(void)
{

	if (thr(1, t5_spin, 0) <= 0) e(100);
	if (thr(2, t2_reader, 0) <= 0) e(101);
	arrived(&done[2]);
	(void)raise(SIGTERM);
	e(102);
}

static void
t5_segv_thread(void *arg)
{
	int * volatile nowhere = (int *)8;

	(void)arg;
	*nowhere = 1;
}

static void
t5_segv(void)
{

	(void)signal(SIGSEGV, SIG_DFL);
	if (thr(1, t5_segv_thread, 0) <= 0) e(110);
	for (;;)
		(void)pause();
}

static void
test97e(void)
{
	struct sigaction sa;
	struct itimerval it;
	sigset_t set, old;
	lwpid_t l1;
	pid_t pid;
	unsigned int c0;
	int status;

	subtest = 5;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = handler;
	if (sigaction(SIGUSR1, &sa, NULL) != 0) e(1);
	if (sigaction(SIGALRM, &sa, NULL) != 0) e(2);

	/* A signal for one thread interrupts that thread. */
	if (pipe(fds) != 0) e(3);
	caught = 0;
	if ((l1 = thr(1, t5_read, 0)) <= 0) e(4);
	arrived(&done[1]);
	if (_lwp_kill(l1, SIGUSR1) != 0) e(5);
	join(l1);
	if (done[1] != 2 || err[1]) e(6);
	if (caught != 1 || caught_by != l1) e(7);

	word = 7;
	caught = 0;
	if ((l1 = thr(1, t5_futex, 0)) <= 0) e(8);
	arrived(&done[1]);
	if (_lwp_kill(l1, SIGUSR1) != 0) e(9);
	join(l1);
	if (done[1] != 2 || err[1]) e(10);
	if (caught != 1 || caught_by != l1) e(11);

	/* Masks are per thread; a signal waits for the thread it is for. */
	go = caught = 0;
	if ((l1 = thr(1, t5_mask, 0)) <= 0) e(12);
	fwait(&done[1], 0);
	if (sigprocmask(SIG_BLOCK, NULL, &set) != 0) e(13);
	if (sigismember(&set, SIGUSR1)) e(14);
	if (_lwp_kill(l1, SIGUSR1) != 0) e(15);
	if (sigpending(&set) != 0) e(16);
	if (sigismember(&set, SIGUSR1)) e(17);
	fset(&go, 1);
	join(l1);
	if (err[1]) e(18);

	/* One for the process goes to a thread that takes it. */
	sigemptyset(&set);
	sigaddset(&set, SIGUSR1);
	sigaddset(&set, SIGALRM);
	if (sigprocmask(SIG_BLOCK, &set, &old) != 0) e(19);
	caught = 0;
	if ((l1 = thr(1, t5_pause, 0)) <= 0) e(20);
	arrived(&done[1]);
	if (kill(getpid(), SIGUSR1) != 0) e(21);
	join(l1);
	if (done[1] != 2 || err[1]) e(22);
	if (caught != 1 || caught_by != l1) e(23);

	/* With all of them blocking it, it stays for whoever is first. */
	caught = 0;
	if (kill(getpid(), SIGUSR1) != 0) e(24);
	if (sigpending(&set) != 0 || !sigismember(&set, SIGUSR1)) e(25);
	if (caught != 0) e(26);
	if ((l1 = thr(1, t5_pause, 0)) <= 0) e(27);
	join(l1);
	if (caught != 1 || caught_by != l1) e(28);
	if (sigpending(&set) != 0 || sigismember(&set, SIGUSR1)) e(29);

	/* So does an alarm. */
	caught = 0;
	if ((l1 = thr(1, t5_pause, 0)) <= 0) e(30);
	memset(&it, 0, sizeof(it));
	it.it_value.tv_usec = 100000;
	if (setitimer(ITIMER_REAL, &it, NULL) != 0) e(31);
	join(l1);
	if (caught != 1 || caught_by != l1) e(32);
	if (sigprocmask(SIG_SETMASK, &old, NULL) != 0) e(33);

	/* A handler that one thread installs is every thread's. */
	if (signal(SIGUSR1, SIG_IGN) == SIG_ERR) e(34);
	if ((l1 = thr(1, t2_reader, 0)) <= 0) e(35);
	arrived(&done[1]);
	if (_lwp_kill(l1, SIGUSR1) != 0) e(36);
	msleep(50);
	if (done[1] != 1) e(37);
	if (write(fds[1], "x", 1) != 1) e(38);
	join(l1);
	if (err[1]) e(39);

	/* Death is for all of them, wherever they are. */
	status = in_child(t5_kill_spinner);
	if (!WIFSIGNALED(status) || WTERMSIG(status) != SIGTERM) e(40);
	status = in_child(t5_segv);
	if (!WIFSIGNALED(status) || WTERMSIG(status) != SIGSEGV) e(41);
	(void)unlink("core");

	/* And so is being stopped. */
	if ((pid = fork()) == -1) e(42);
	if (pid == 0) {
		errct = 0;
		counter = 0;
		if (thr(1, t5_spin, 0) <= 0) _exit(1);
		for (;;) {
			c0 = counter;
			(void)write(fds[1], &c0, sizeof(c0));
			msleep(20);
		}
	}
	msleep(200);
	if (kill(pid, SIGSTOP) != 0) e(43);
	if (waitpid(pid, &status, WUNTRACED) != pid) e(44);
	if (!WIFSTOPPED(status) || WSTOPSIG(status) != SIGSTOP) e(45);
	{
		unsigned int v0 = 0, v1 = 0;
		int i, fl;

		if ((fl = fcntl(fds[0], F_GETFL)) == -1) e(46);
		if (fcntl(fds[0], F_SETFL, fl | O_NONBLOCK) != 0) e(47);
		while (read(fds[0], &v0, sizeof(v0)) == sizeof(v0))
			;
		msleep(300);
		if (read(fds[0], &v1, sizeof(v1)) != -1) e(48);
		if (fcntl(fds[0], F_SETFL, fl) != 0) e(49);
		if (kill(pid, SIGCONT) != 0) e(50);
		if (read(fds[0], &v1, sizeof(v1)) != sizeof(v1)) e(51);
		/* The spinner runs again. */
		for (i = 0; i < 1000; i++) {
			if (read(fds[0], &v0, sizeof(v0)) != sizeof(v0)) e(52);
			if (v1 != v0) break;
		}
		if (v1 == v0) e(53);
	}
	if (kill(pid, SIGKILL) != 0) e(54);
	if (waitpid(pid, &status, 0) != pid) e(55);
	if (!WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL) e(56);

	(void)close(fds[0]);
	(void)close(fds[1]);
	(void)signal(SIGUSR1, SIG_DFL);
	(void)signal(SIGALRM, SIG_DFL);
}

/*---------------------------------------------------------------------------*
 * 6: fork, wait, exec and exit.
 *---------------------------------------------------------------------------*/
static void
t6_forker(void *arg)
{
	int status, nr = (intptr_t)arg;
	pid_t pid;

	if ((pid = fork()) == -1) {
		err[nr] = 1;
		return;
	}
	if (pid == 0) {
		/* The child is this thread, alone. */
		lwpid_t gone;

		if (_lwp_wait(0, &gone) != -1 || errno != ESRCH) _exit(1);
		if (getppid() <= 0) _exit(2);
		msleep(100);
		_exit(40 + nr);
	}
	/* Any thread may wait for any child of the process. */
	if (waitpid(pid, &status, 0) != pid) err[nr] = 2;
	else if (!WIFEXITED(status) || WEXITSTATUS(status) != 40 + nr)
		err[nr] = 3;
}

static void
t6_forker2(void *arg)
{
	int nr = (intptr_t)arg;
	pid_t pid;

	if ((pid = fork()) == 0)
		_exit(9);
	pids[nr] = pid;
}

static void
t6_exit_thread(void *arg)
{

	(void)arg;
	msleep(50);
	_exit(33);
}

static void
t6_exit_other(void)
{
	char c;

	if (pipe(fds) != 0) e(100);
	if (thr(1, t5_spin, 0) <= 0) e(101);
	if (thr(2, t6_exit_thread, 0) <= 0) e(102);
	(void)read(fds[0], &c, 1);
	e(103);
}

static void
t6_late(void *arg)
{

	(void)arg;
	msleep(100);
	done[0] = 1;
	/* The last one: the process ends with it, and well. */
}

static void
t6_main_first(void)
{

	if (thr(1, t6_late, 0) <= 0) _exit(1);
	(void)_lwp_exit();
	_exit(2);
}

static void
t6_join_main(void *arg)
{
	lwpid_t gone;

	(void)arg;
	if (_lwp_wait(self[0], &gone) != 0) _exit(3);
	if (gone != self[0]) _exit(4);
	_exit(21);
}

static void
t6_main_joined(void)
{

	self[0] = _lwp_self();
	if (thr(1, t6_join_main, 0) <= 0) _exit(1);
	msleep(50);
	(void)_lwp_exit();
	_exit(2);
}

static void
t6_exec(void)
{
	static char *argv[] = { "sh", "-c", "exit 17", NULL };

	if (pipe(fds) != 0) e(110);
	/* A failed one leaves them alone. */
	go = 0;
	if (thr(1, t5_spin, 0) <= 0) e(111);
	if (thr(2, t2_reader, 0) <= 0) e(112);
	if (thr(3, t3_locker, 0) <= 0) e(113);
	if (execv("/nonexistent", argv) != -1 || errno != ENOENT) e(114);
	if (!counting()) e(115);
	arrived(&done[2]);
	if (done[2] != 1) e(116);
	(void)execv("/bin/sh", argv);
	e(117);
}

static void
t6_exec_thread(void *arg)
{
	static char *argv[] = { "sh", "-c", "exit 18", NULL };

	(void)arg;
	/* Not possible from here; to be told so is what matters. */
	if (execv("/bin/sh", argv) == -1 && errno == ENOTSUP)
		_exit(19);
	_exit(20);
}

static void
t6_exec_other(void)
{

	if (thr(1, t6_exec_thread, 0) <= 0) e(120);
	for (;;)
		(void)pause();
}

static void
t6_storm_thread(void *arg)
{
	char c;

	switch ((intptr_t)arg % 4) {
	case 0: for (;;) (void)getpid();
	case 1: (void)read(fds[0], &c, 1); break;
	case 2: for (;;) counter++;
	case 3: for (;;) (void)lseek(0, 0, SEEK_CUR);
	}
}

static void
t6_storm(void)
{
	int i;

	if (pipe(fds) != 0) _exit(1);
	for (i = 1; i <= MAX_THREADS; i++)
		if (thr(i, t6_storm_thread, 0) <= 0) _exit(2);
	/* While they are at it. */
	_exit(3);
}

/* The process is ended by a thread while its main thread makes calls to VFS,
 * and VFS has something to do for the exit: files that no one else has open.
 */
static void
t6_exit_late(void *arg)
{

	(void)arg;
	arrived(&done[0]);
	_exit(34);
}

static void
t6_busy_main(void)
{
	char name[32];
	struct stat st;
	int i, fd;

	done[0] = 0;
	for (i = 0; i < 8; i++) {
		(void)snprintf(name, sizeof(name), "busy%d", i);
		if ((fd = open(name, O_CREAT | O_RDWR, 0600)) == -1) _exit(1);
		(void)unlink(name);
		if (write(fd, name, sizeof(name)) != sizeof(name)) _exit(2);
	}
	if (thr(1, t6_exit_late, 0) <= 0) _exit(3);
	done[0] = 1;
	for (;;)
		(void)stat("/", &st);
}

/* Opens that fail late, in the driver, while another thread forks. */
static void
t6_opener(void *arg)
{
	int fd, nr = (intptr_t)arg;

	while (!go) {
		if ((fd = open("/dev/ptyp0", O_RDWR)) != -1) {
			err[nr] = 1;
			(void)close(fd);
		}
		counter++;
	}
}

static void
t6_fork_open(void)
{
	lwpid_t l1, l2;
	int i, fd, status;
	pid_t pid;

	/* Only one can have the controlling side; the next is refused. */
	if ((fd = open("/dev/ptyp0", O_RDWR)) == -1)
		return;
	go = 0;
	if ((l1 = thr(1, t6_opener, 0)) <= 0) e(130);
	if ((l2 = thr(2, t6_opener, 0)) <= 0) e(131);
	if (!counting()) e(132);
	for (i = 0; i < 60; i++) {
		if ((pid = fork()) == -1) e(133);
		if (pid == 0)
			_exit(0);
		if (waitpid(pid, &status, 0) != pid) e(134);
		if (status != 0) e(135);
	}
	go = 1;
	join(l1);
	join(l2);
	if (err[1] || err[2]) e(136);
	(void)close(fd);
}

static void
test97f(void)
{
	lwpid_t lid[MAX_THREADS + 1];
	int i, status;

	subtest = 6;

	for (i = 1; i <= 4; i++)
		if ((lid[i] = thr(i, t6_forker, 0)) <= 0) e(1);
	for (i = 1; i <= 4; i++) {
		join(lid[i]);
		if (err[i]) e(2);
	}
	if (waitpid(-1, &status, 0) != -1 || errno != ECHILD) e(3);

	/* The child of a thread that has ended is still ours. */
	if ((lid[1] = thr(1, t6_forker2, 0)) <= 0) e(4);
	join(lid[1]);
	if (pids[1] <= 0) e(5);
	if (waitpid(pids[1], &status, 0) != pids[1]) e(6);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 9) e(7);

	status = in_child(t6_exit_other);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 33) e(8);
	status = in_child(t6_main_first);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) e(9);
	status = in_child(t6_main_joined);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 21) e(10);
	status = in_child(t6_exec);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 17) e(11);
	status = in_child(t6_exec_other);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 19) e(12);

	for (i = 0; i < 20; i++) {
		status = in_child(t6_storm);
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 3) e(13);
	}
	for (i = 0; i < 20; i++) {
		status = in_child(t6_busy_main);
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 34) e(14);
	}
	status = in_child(t6_fork_open);
	if (status != 0) e(15);
}

/*---------------------------------------------------------------------------*
 * 7: memory, time and limits.
 *---------------------------------------------------------------------------*/
static char * volatile map;

static void
t7_map(void *arg)
{
	int i, nr = (intptr_t)arg;

	map = mmap(NULL, 1024 * 1024, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANON, -1, 0);
	if (map == MAP_FAILED) err[nr] = 1;
	for (i = 0; i < 1024 * 1024; i += 4096)
		map[i] = i / 4096;
	/* A stack that has to grow a bit, too. */
	{
		volatile char big[STACK_SIZE / 2];

		big[0] = 1;
		big[sizeof(big) - 1] = big[0];
	}
}

static void
t7_double(void *arg)
{
	int i, nr = (intptr_t)arg;
	volatile double x = nr;

	/* Each its own registers. */
	for (i = 0; i < 3000000; i++)
		x = x + 1.0;
	if (x != nr + 3000000.0) err[nr] = 1;
}

static void
t7_wait(void *arg)
{

	(void)arg;
	fwait(&go, 0);
}

static void
t7_many(void)
{
	ucontext_t uc;
	lwpid_t lid;
	char *s;
	int n;

	/* Until there are no more; then the system is still there. */
	s = mmap(NULL, 400 * 8192, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANON, -1, 0);
	if (s == MAP_FAILED) e(100);
	go = 0;
	for (n = 0; n < 400; n++) {
		memset(&uc, 0, sizeof(uc));
		_lwp_makecontext(&uc, t7_wait, NULL, NULL, s + n * 8192, 8192);
		if (_lwp_create(&uc, 0, &lid) != 0)
			break;
	}
	if (n < 50 || n == 400) e(101);
	if (errno != EAGAIN && errno != ENOMEM) e(102);
	if (_lwp_self() <= 0) e(103);
	/* All end at once. */
}

static void
test97g(void)
{
	struct tms t0, t1;
	lwpid_t lid[MAX_THREADS + 1];
	int i;

	subtest = 7;

	if ((lid[1] = thr(1, t7_map, 0)) <= 0) e(1);
	join(lid[1]);
	if (err[1]) e(2);
	for (i = 0; i < 1024 * 1024; i += 4096)
		if (map[i] != (char)(i / 4096)) {
			e(3);
			break;
		}
	if (munmap(map, 1024 * 1024) != 0) e(4);

	(void)times(&t0);
	for (i = 1; i <= 4; i++)
		if ((lid[i] = thr(i, t7_double, 0)) <= 0) e(5);
	for (i = 1; i <= 4; i++) {
		join(lid[i]);
		if (err[i]) e(6);
	}
	(void)times(&t1);
	/* Their time is ours, also now that they are gone. */
	if (t1.tms_utime <= t0.tms_utime) e(7);

	if (in_child(t7_many) != 0) e(8);

	/* The main thread still has its own thread-local block. */
	if (tls_var != 5) e(9);
}

int
main(int argc, char **argv)
{
	int i, m;

	start(97);

	m = (argc == 2) ? atoi(argv[1]) : 0xff;

	stacks = mmap(NULL, (MAX_THREADS + 1) * STACK_SIZE,
	    PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	if (stacks == MAP_FAILED) {
		e(0);
		quit();
	}

	for (i = 0; i < ITERATIONS; i++) {
		if (m & 0x01) test97a();
		if (m & 0x02) test97b();
		if (m & 0x04) test97c();
		if (m & 0x08) test97d();
		if (m & 0x10) test97e();
		if (m & 0x20) test97f();
		if (m & 0x40) test97g();
	}

	quit();
	return -1;	/* not reached */
}
