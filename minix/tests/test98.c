/* POSIX threads: libpthread, and what libc has to do for its threads.
 *
 * test97 is about the kernel's threads underneath.  A number as argument is a
 * bit mask of the parts to run.
 */
#include <sys/types.h>
#include <sys/wait.h>
#include <dirent.h>
#include <errno.h>
#include <lwp.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int max_error = 5;
#include "common.h"

#define N 4

#define OK(call)	do { if ((errno = (call)) != 0) e(__LINE__); } while (0)
#define IS(call, val)	do { if ((errno = (call)) != (val)) e(__LINE__); } \
			while (0)

static void
nap(int ms)
{
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };

	(void)nanosleep(&ts, NULL);
}

static struct timespec
in_ms(clockid_t clk, int ms)
{
	struct timespec ts;

	if (clock_gettime(clk, &ts) != 0) e(__LINE__);
	ts.tv_nsec += (ms % 1000) * 1000000L;
	ts.tv_sec += ms / 1000 + ts.tv_nsec / 1000000000;
	ts.tv_nsec %= 1000000000;
	return ts;
}

/*---- 1: beginning and end ----*/

static volatile int counter;

static void *
t1_ret(void *arg)
{
	__sync_add_and_fetch(&counter, 1);
	return (void *)((uintptr_t)arg + 1);
}

static void *
t1_exit(void *arg)
{
	pthread_exit(arg);
}

static void *
t1_attr(void *arg)
{
	pthread_attr_t a;
	void *stack;
	size_t size;
	char here[200 * 1024];

	memset(here, 1, sizeof(here));
	OK(pthread_getattr_np(pthread_self(), &a));
	OK(pthread_attr_getstack(&a, &stack, &size));
	OK(pthread_attr_destroy(&a));
	if (size != 256 * 1024) e(1);
	if ((char *)stack > here || (char *)stack + size < here + sizeof(here))
		e(2);
	return here[1000] == 1 ? arg : NULL;
}

static void
part1(void)
{
	pthread_t t[N], d;
	pthread_attr_t a;
	void *v;
	int i, k;

	for (k = 0; k < 20; k++) {
		for (i = 0; i < N; i++)
			OK(pthread_create(&t[i], NULL, k & 1 ? t1_ret :
			    t1_exit, (void *)(uintptr_t)(i * 10)));
		for (i = N - 1; i >= 0; i--) {
			OK(pthread_join(t[i], &v));
			if (v != (void *)(uintptr_t)(i * 10 + (k & 1))) e(3);
		}
	}
	IS(pthread_join(t[0], NULL), ESRCH);
	IS(pthread_join(pthread_self(), NULL), EDEADLK);

	/* Many more in a row than the system has slots. */
	counter = 0;
	OK(pthread_attr_init(&a));
	OK(pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED));
	for (i = 0; i < 300; i++) {
		if ((k = pthread_create(&d, i & 1 ? &a : NULL, t1_ret,
		    NULL)) == EAGAIN) {
			nap(10);	/* they do not end fast enough */
			i--;
			continue;
		}
		OK(k);
		if (!(i & 1))
			OK(pthread_detach(d));
	}
	for (i = 0; i < 500 && counter != 300; i++)
		nap(10);
	if (counter != 300) e(4);
	OK(pthread_attr_destroy(&a));

	OK(pthread_attr_init(&a));
	OK(pthread_attr_setstacksize(&a, 256 * 1024));
	OK(pthread_create(&d, &a, t1_attr, &a));
	OK(pthread_join(d, &v));
	if (v != &a) e(5);
	OK(pthread_attr_destroy(&a));
}

/*---- 2: mutexes ----*/

static pthread_mutex_t m2 = PTHREAD_MUTEX_INITIALIZER;
static int plain;

static void *
t2_count(void *arg)
{
	int i;

	for (i = 0; i < 20000; i++) {
		if (i % 7 != 0 || pthread_mutex_trylock(&m2) != 0)
			OK(pthread_mutex_lock(&m2));
		plain++;
		OK(pthread_mutex_unlock(&m2));
	}
	return NULL;
}

static void *
t2_other(void *arg)
{
	pthread_mutex_t *m = arg;
	struct timespec ts = in_ms(CLOCK_REALTIME, 50);

	IS(pthread_mutex_trylock(m), EBUSY);
	IS(pthread_mutex_timedlock(m, &ts), ETIMEDOUT);
	return NULL;
}

static void
part2(void)
{
	pthread_mutexattr_t a;
	pthread_mutex_t m;
	pthread_t t[N];
	int i, type;

	plain = 0;
	for (i = 0; i < N; i++)
		OK(pthread_create(&t[i], NULL, t2_count, NULL));
	for (i = 0; i < N; i++)
		OK(pthread_join(t[i], NULL));
	if (plain != N * 20000) e(1);

	for (type = PTHREAD_MUTEX_NORMAL; type <= PTHREAD_MUTEX_RECURSIVE;
	    type++) {
		OK(pthread_mutexattr_init(&a));
		OK(pthread_mutexattr_settype(&a, type));
		OK(pthread_mutex_init(&m, &a));
		OK(pthread_mutexattr_destroy(&a));
		if (type != PTHREAD_MUTEX_NORMAL)
			IS(pthread_mutex_unlock(&m), EPERM);
		OK(pthread_mutex_lock(&m));
		OK(pthread_create(&t[0], NULL, t2_other, &m));
		OK(pthread_join(t[0], NULL));
		if (type == PTHREAD_MUTEX_ERRORCHECK)
			IS(pthread_mutex_lock(&m), EDEADLK);
		if (type == PTHREAD_MUTEX_RECURSIVE) {
			OK(pthread_mutex_lock(&m));
			OK(pthread_mutex_unlock(&m));
			OK(pthread_create(&t[0], NULL, t2_other, &m));
			OK(pthread_join(t[0], NULL));
		}
		IS(pthread_mutex_destroy(&m), EBUSY);
		OK(pthread_mutex_unlock(&m));
		OK(pthread_mutex_destroy(&m));
	}
}

/*---- 3: condition variables ----*/

static pthread_mutex_t m3 = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t full = PTHREAD_COND_INITIALIZER;
static pthread_cond_t empty = PTHREAD_COND_INITIALIZER;
static int box[4], nbox, sum3, done3;

static void *
t3_take(void *arg)
{
	OK(pthread_mutex_lock(&m3));
	for (;;) {
		while (nbox == 0 && !done3)
			OK(pthread_cond_wait(&full, &m3));
		if (nbox == 0)
			break;
		sum3 += box[--nbox];
		OK(pthread_cond_signal(&empty));
	}
	OK(pthread_mutex_unlock(&m3));
	return NULL;
}

static void
part3(void)
{
	pthread_condattr_t a;
	pthread_cond_t c;
	pthread_t t[N];
	struct timespec ts;
	clockid_t clk;
	int i, r;

	nbox = sum3 = done3 = 0;
	for (i = 0; i < N; i++)
		OK(pthread_create(&t[i], NULL, t3_take, NULL));
	for (i = 1; i <= 5000; i++) {
		OK(pthread_mutex_lock(&m3));
		while (nbox == 4)
			OK(pthread_cond_wait(&empty, &m3));
		box[nbox++] = i;
		OK(pthread_cond_signal(&full));
		OK(pthread_mutex_unlock(&m3));
	}
	OK(pthread_mutex_lock(&m3));
	done3 = 1;
	OK(pthread_cond_broadcast(&full));
	OK(pthread_mutex_unlock(&m3));
	for (i = 0; i < N; i++)
		OK(pthread_join(t[i], NULL));
	if (sum3 != 5000 * 5001 / 2) e(1);

	for (i = 0; i < 2; i++) {
		clk = i ? CLOCK_MONOTONIC : CLOCK_REALTIME;
		OK(pthread_condattr_init(&a));
		OK(pthread_condattr_setclock(&a, clk));
		OK(pthread_cond_init(&c, &a));
		OK(pthread_condattr_destroy(&a));
		OK(pthread_mutex_lock(&m3));
		ts = in_ms(clk, 100);
		while ((r = pthread_cond_timedwait(&c, &m3, &ts)) == 0)
			;
		if (r != ETIMEDOUT) e(2);
		if (in_ms(clk, 0).tv_sec < ts.tv_sec) e(3);
		OK(pthread_mutex_unlock(&m3));
		OK(pthread_cond_destroy(&c));
	}
}

/*---- 4: the others ----*/

static pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;
static pthread_barrier_t bar;
static pthread_spinlock_t spin;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static sem_t sem;
static int pair[2], serial, onced, spun;
static volatile int inside;

static void
t4_once(void)
{
	nap(20);
	onced++;
}

static void *
t4_all(void *arg)
{
	int i, k, r;

	OK(pthread_once(&once, t4_once));
	if (onced != 1) e(1);

	for (i = 0; i < 2000; i++) {
		if (i % 5 == 0) {
			OK(pthread_rwlock_wrlock(&rw));
			k = ++pair[0];
			if (pair[1] != k - 1) e(2);
			pair[1] = k;
		} else {
			OK(pthread_rwlock_rdlock(&rw));
			if (pair[0] != pair[1]) e(3);
			if (i % 50 == 1) {	/* again, writers or not */
				OK(pthread_rwlock_rdlock(&rw));
				OK(pthread_rwlock_unlock(&rw));
			}
		}
		OK(pthread_rwlock_unlock(&rw));
	}

	for (i = 0; i < 200; i++) {
		r = pthread_barrier_wait(&bar);
		if (r == PTHREAD_BARRIER_SERIAL_THREAD)
			__sync_add_and_fetch(&serial, 1);
		else if (r != 0)
			e(4);
	}

	for (i = 0; i < 2000; i++) {
		OK(pthread_spin_lock(&spin));
		spun++;
		OK(pthread_spin_unlock(&spin));
	}

	for (i = 0; i < 1000; i++) {
		if (sem_wait(&sem) != 0) e(5);
		if (__sync_add_and_fetch(&inside, 1) > 2) e(6);
		__sync_sub_and_fetch(&inside, 1);
		if (sem_post(&sem) != 0) e(7);
	}
	return NULL;
}

static void
part4(void)
{
	pthread_t t[N];
	struct timespec ts;
	int i;

	pair[0] = pair[1] = serial = spun = 0;
	OK(pthread_barrier_init(&bar, NULL, N));
	OK(pthread_spin_init(&spin, PTHREAD_PROCESS_PRIVATE));
	if (sem_init(&sem, 0, 2) != 0) e(8);
	for (i = 0; i < N; i++)
		OK(pthread_create(&t[i], NULL, t4_all, NULL));
	for (i = 0; i < N; i++)
		OK(pthread_join(t[i], NULL));
	if (pair[0] != N * 400 || serial != 200 || spun != N * 2000) e(9);
	if (sem_getvalue(&sem, &i) != 0 || i != 2) e(10);
	if (sem_wait(&sem) != 0 || sem_wait(&sem) != 0) e(11);
	if (sem_trywait(&sem) != -1 || errno != EAGAIN) e(12);
	ts = in_ms(CLOCK_REALTIME, 50);
	if (sem_timedwait(&sem, &ts) != -1 || errno != ETIMEDOUT) e(13);
	if (sem_destroy(&sem) != 0) e(14);
	OK(pthread_barrier_destroy(&bar));
	OK(pthread_spin_destroy(&spin));

	OK(pthread_rwlock_wrlock(&rw));
	IS(pthread_rwlock_tryrdlock(&rw), EBUSY);
	IS(pthread_rwlock_wrlock(&rw), EDEADLK);
	OK(pthread_rwlock_unlock(&rw));
	IS(pthread_rwlock_unlock(&rw), EPERM);
}

/*---- 5: malloc and stdio ----*/

static FILE *file5;

static void *
t5_malloc(void *arg)
{
	enum { SLOTS = 64 };
	unsigned char *p[SLOTS], mine = (unsigned char)(uintptr_t)arg;
	size_t size[SLOTS], j;
	unsigned seed = mine;
	int i, k;

	memset(p, 0, sizeof(p));
	for (i = 0; i < 20000; i++) {
		k = rand_r(&seed) % SLOTS;
		if (p[k] != NULL) {
			for (j = 0; j < size[k]; j += 1 + size[k] / 16)
				if (p[k][j] != (unsigned char)(mine + k)) {
					e(1);
					return NULL;
				}
			if (i % 3 != 0) {
				free(p[k]);
				p[k] = NULL;
				continue;
			}
		}
		size[k] = 1 + rand_r(&seed) % (i % 50 == 0 ? 20000 : 300);
		if ((p[k] = realloc(p[k], size[k])) == NULL) {
			e(2);
			return NULL;
		}
		memset(p[k], mine + k, size[k]);
	}
	for (k = 0; k < SLOTS; k++)
		free(p[k]);
	return NULL;
}

static void *
t5_print(void *arg)
{
	int i, n = (int)(uintptr_t)arg;

	for (i = 0; i < 1000; i++)
		if (fprintf(file5, "%d %d %.3f %s\n", n, i, i / 8.0,
		    "the quick brown fox") < 0) e(3);
	return NULL;
}

static void
part5(void)
{
	char line[100], want[100];
	int i, n, k, next[N];
	pthread_t t[N];

	for (i = 0; i < N; i++)
		OK(pthread_create(&t[i], NULL, t5_malloc,
		    (void *)(uintptr_t)(i * 64)));
	for (i = 0; i < N; i++)
		OK(pthread_join(t[i], NULL));

	if ((file5 = fopen("t5", "w+")) == NULL) {
		e(4);
		return;
	}
	for (i = 0; i < N; i++)
		OK(pthread_create(&t[i], NULL, t5_print, (void *)(uintptr_t)i));
	for (i = 0; i < N; i++)
		OK(pthread_join(t[i], NULL));

	/* Every line whole, and those of a thread in order. */
	rewind(file5);
	memset(next, 0, sizeof(next));
	for (i = 0; fgets(line, sizeof(line), file5) != NULL; i++) {
		if (sscanf(line, "%d %d", &n, &k) != 2 || n < 0 || n >= N ||
		    k != next[n]++) {
			e(5);
			break;
		}
		snprintf(want, sizeof(want), "%d %d %.3f %s\n", n, k, k / 8.0,
		    "the quick brown fox");
		if (strcmp(line, want) != 0) e(6);
	}
	if (i != N * 1000) e(7);
	fclose(file5);
}

/*---- 6: what is a thread's own; cancellation ----*/

static pthread_key_t key;
static __thread int own = 7;
static volatile int dtors, cleanups, ready;

static void
t6_dtor(void *v)
{
	if (v != pthread_self()) e(1);
	if (pthread_getspecific(key) != NULL) e(2);
	/* Once more: it has to be called again. */
	if (__sync_add_and_fetch(&dtors, 1) % 2 == 1)
		OK(pthread_setspecific(key, v));
}

static void
t6_cleanup(void *v)
{
	cleanups = cleanups * 10 + (int)(uintptr_t)v;
}

static void
t6_unlock(void *m)
{
	OK(pthread_mutex_unlock(m));
}

static void *
t6_own(void *arg)
{
	int i;

	if (own != 7 || pthread_getspecific(key) != NULL) e(3);
	OK(pthread_setspecific(key, pthread_self()));
	for (i = 0; i < 500; i++) {
		own = i;
		errno = i;
		if (i % 100 == 0)
			nap(1);
		else
			sched_yield();
		if (own != i) e(4);
		if (i % 100 != 0 && errno != i) e(5);
	}
	pthread_cleanup_push(t6_cleanup, (void *)1);
	pthread_cleanup_push(t6_cleanup, (void *)2);
	pthread_cleanup_push(t6_cleanup, (void *)3);
	pthread_cleanup_pop(1);
	pthread_exit(NULL);
	pthread_cleanup_pop(0);
	pthread_cleanup_pop(0);
	return NULL;
}

static void *
t6_wait(void *arg)
{
	static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
	static pthread_cond_t c = PTHREAD_COND_INITIALIZER;
	sem_t s;
	int old;

	switch ((int)(uintptr_t)arg) {
	case 0:
		OK(pthread_mutex_lock(&m));
		pthread_cleanup_push(t6_unlock, &m);
		ready = 1;
		for (;;)
			OK(pthread_cond_wait(&c, &m));
		pthread_cleanup_pop(1);
		break;
	case 1:
		if (sem_init(&s, 0, 0) != 0) e(6);
		ready = 1;
		(void)sem_wait(&s);
		break;
	case 2:
		OK(pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old));
		if (old != PTHREAD_CANCEL_ENABLE) e(7);
		ready = 1;
		nap(50);
		pthread_testcancel();
		__sync_add_and_fetch(&counter, 1);
		OK(pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, &old));
		pthread_testcancel();
		break;
	case 3:
		ready = 1;
		for (;;)
			pthread_testcancel();
	}
	e(8);
	return NULL;
}

static volatile int got;

static void
t6_handler(int sig)
{
	if (pthread_self() == (pthread_t)pthread_getspecific(key))
		got = 1;
}

static void *
t6_signal(void *arg)
{
	OK(pthread_setspecific(key, pthread_self()));
	dtors = 1;			/* no second round */
	ready = 1;
	while (!got)
		nap(5);
	return NULL;
}

static void
part6(void)
{
	struct sigaction sa;
	pthread_t t;
	void *v;
	int i;

	OK(pthread_key_create(&key, t6_dtor));
	dtors = cleanups = 0;
	OK(pthread_create(&t, NULL, t6_own, NULL));
	OK(pthread_join(t, NULL));
	if (dtors != 2) e(9);
	if (cleanups != 321) e(10);

	counter = 0;
	for (i = 0; i < 4 * 10; i++) {
		ready = 0;
		OK(pthread_create(&t, NULL, t6_wait,
		    (void *)(uintptr_t)(i % 4)));
		while (!ready)
			sched_yield();
		if (i & 8)
			nap(5);
		OK(pthread_cancel(t));
		OK(pthread_join(t, &v));
		if (v != PTHREAD_CANCELED) e(11);
	}
	if (counter != 10) e(12);

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = t6_handler;
	if (sigaction(SIGUSR1, &sa, NULL) != 0) e(13);
	ready = got = 0;
	OK(pthread_create(&t, NULL, t6_signal, NULL));
	while (!ready)
		sched_yield();
	OK(pthread_kill(t, SIGUSR1));
	OK(pthread_join(t, NULL));
	if (!got) e(14);
	OK(pthread_key_delete(key));
}

/*---- 7: fork ----*/

static volatile int stop7;

static void *
t7_busy(void *arg)
{
	void *p;
	int i;

	for (i = 0; !stop7; i++) {
		if ((p = malloc(1 + i % 5000)) == NULL) e(1);
		free(p);
	}
	return NULL;
}

static void *
t7_child(void *arg)
{
	free(malloc(100));
	return arg;
}

static void *
t7_fork(void *arg)
{
	int i, status;
	pthread_t t;
	void *v;
	pid_t pid;

	for (i = 0; i < 20; i++) {
		if ((pid = fork()) == 0) {
			errct = 0;
			free(malloc(3000));
			OK(pthread_create(&t, NULL, t7_child, &i));
			OK(pthread_join(t, &v));
			if (v != &i) e(2);
			if (errct != 0)
				_exit(1);
			/* The last thread to end ends the process. */
			if (i & 1)
				pthread_exit(NULL);
			_exit(0);
		}
		if (pid < 0) e(3);
		if (waitpid(pid, &status, 0) != pid || status != 0) e(4);
	}
	return NULL;
}

static void
part7(void)
{
	pthread_t t[2], f;
	int i;

	stop7 = 0;
	for (i = 0; i < 2; i++)
		OK(pthread_create(&t[i], NULL, t7_busy, NULL));
	(void)t7_fork(NULL);
	OK(pthread_create(&f, NULL, t7_fork, NULL));
	OK(pthread_join(f, NULL));
	stop7 = 1;
	for (i = 0; i < 2; i++)
		OK(pthread_join(t[i], NULL));
}

/*---- 8: ends of a process; parking ----*/

static void *
t8_later(void *arg)
{
	void *v = NULL;

	/* The main thread is a thread like the others. */
	OK(pthread_join(*(pthread_t *)arg, &v));
	if (v != (void *)5) e(1);
	nap(20);
	if (errct == 0)
		exit(9);
	return NULL;
}

static void *
t8_park(void *arg)
{
	struct timespec ts = { 0, 30000000 };
	lwpid_t lid = _lwp_self();

	/* One unpark() beforehand is remembered, not two. */
	if (_lwp_unpark(lid, NULL) != 0 || _lwp_unpark(lid, NULL) != 0) e(2);
	if (_lwp_park(CLOCK_MONOTONIC, 0, NULL, 0, NULL, NULL) != -1 ||
	    errno != EALREADY) e(3);
	if (_lwp_park(CLOCK_MONOTONIC, 0, &ts, 0, NULL, NULL) != -1 ||
	    errno != ETIMEDOUT) e(4);
	*(volatile lwpid_t *)arg = lid;
	while (_lwp_park(CLOCK_MONOTONIC, 0, NULL, 0, NULL, NULL) != 0)
		if (errno == EALREADY)
			break;
	return NULL;
}

static void
part8(void)
{
	volatile lwpid_t lid = 0;
	static pthread_t me;
	pthread_t t;
	int status;
	pid_t pid;

	if ((pid = fork()) == 0) {
		errct = 0;
		me = pthread_self();
		OK(pthread_create(&t, NULL, t8_later, &me));
		pthread_exit((void *)5);
	}
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 9) e(5);

	OK(pthread_create(&t, NULL, t8_park, __UNVOLATILE(&lid)));
	while (lid == 0)
		sched_yield();
	if (_lwp_unpark(lid, NULL) != 0) e(6);
	OK(pthread_join(t, NULL));
	if (_lwp_unpark(lid, NULL) != -1 || errno != ESRCH) e(7);
}

int
main(int argc, char **argv)
{
	static void (*const part[])(void) = {
		part1, part2, part3, part4, part5, part6, part7, part8
	};
	int i, mask = argc > 1 ? atoi(argv[1]) : 0xff;
	DIR *dir;

	start(98);
	/* Opened before the first thread, read and closed after it. */
	if ((dir = opendir("/")) == NULL) e(1);
	for (i = 0; i < 8; i++) {
		subtest = i + 1;
		if (mask & (1 << i))
			part[i]();
	}
	if (dir != NULL && (readdir(dir) == NULL || closedir(dir) != 0)) e(2);
	quit();
	return -1;
}
