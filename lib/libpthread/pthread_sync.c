/*
 * Everything a thread waits for: mutexes, condition variables, read-write
 * locks, barriers, spin locks, pthread_once().  All of it is on __futex(2).
 * The names libc takes its own locks by (reentrant.h) are here as well, and
 * replace the ones that do nothing in its thread-stub.c.
 */
#include <sys/cdefs.h>

#include "pthread_int.h"

#include <stdlib.h>
#include <string.h>

/*---------------------------------------------------------------------------*
 *	waiting and waking						     *
 *---------------------------------------------------------------------------*/

int
pthread__wait(volatile int *p, int val, clockid_t clk,
	const struct timespec *until)
{
	int r, op = FUTEX_WAIT_BITSET_PRIVATE, saved = errno;

	if (clk == CLOCK_REALTIME)
		op |= FUTEX_CLOCK_REALTIME;
	if (until != NULL && until->tv_sec < 0)
		return ETIMEDOUT;
	r = __futex(p, op, val, until, NULL, 0, FUTEX_BITSET_MATCH_ANY);
	if (r != 0) {
		r = errno == EAGAIN ? 0 : errno;
		errno = saved;
	}
	return r;
}

/*
 * pthread_cancel() wakes whoever waits on the word it finds in pt_waiton, and
 * goes on doing so until the thread has taken the word away: it cannot know
 * whether we are asleep already.  Others that wait there wake up for nothing,
 * which every wait has to put up with anyway.
 */
int
pthread__cwait(volatile int *p, int val, clockid_t clk,
	const struct timespec *until)
{
	pthread_t self = pthread_self();
	int r;

	if (self->pt_canceloff || self->pt_exiting)
		return pthread__wait(p, val, clk, until);
	STORE(&self->pt_waiton, p);
	r = LOAD(&self->pt_cancelled) ? 0 :
	    pthread__wait(p, val, clk, until);
	STORE(&self->pt_waiton, NULL);
	return r;
}

void
pthread__wake(volatile int *p, int n)
{
	int saved = errno;

	(void)__futex(p, FUTEX_WAKE_PRIVATE, n, NULL, NULL, 0, 0);
	errno = saved;
}

#define ALL	0x7fffffff

/* Who is about to let go is likely to do so soon, if it runs: with more than
 * one CPU it does.  A few looks are cheaper than a sleep.
 */
#define SPINS	40

static inline void
spin_pause(void)
{
#if defined(__x86_64__) || defined(__i386__)
	__asm volatile("pause");
#elif defined(__aarch64__)
	__asm volatile("yield");
#endif
}

/* From "Futexes are tricky" by Ulrich Drepper: 0 free, 1 taken, 2 taken and
 * somebody may be waiting.
 */
static int
lock_until(volatile int *l, clockid_t clk, const struct timespec *until)
{
	int c, i, r;

	if ((c = CAS(l, 0, 1)) == 0)
		return 0;
	for (i = 0; i < SPINS && c == 1; i++) {
		spin_pause();
		if ((c = *l) == 0 && (c = CAS(l, 0, 1)) == 0)
			return 0;
	}
	while (SWAP(l, 2) != 0) {
		r = pthread__wait(l, 2, clk, until);
		if (r == ETIMEDOUT || r == EINVAL)
			return r;
	}
	return 0;
}

void
pthread__lock(volatile int *l)
{

	(void)lock_until(l, CLOCK_MONOTONIC, NULL);
}

void
pthread__unlock(volatile int *l)
{

	if (SWAP(l, 0) == 2)
		pthread__wake(l, 1);
}

/*---------------------------------------------------------------------------*
 *	mutexes								     *
 *---------------------------------------------------------------------------*/

int
pthread_mutexattr_init(pthread_mutexattr_t *a)
{

	a->ptma_magic = 0x22220002;
	a->ptma_private = NULL;
	return 0;
}

int
pthread_mutexattr_destroy(pthread_mutexattr_t *a)
{

	a->ptma_magic = 0;
	return 0;
}

int
pthread_mutexattr_gettype(const pthread_mutexattr_t *a, int *type)
{

	*type = (int)(intptr_t)a->ptma_private;
	return 0;
}

int
pthread_mutexattr_settype(pthread_mutexattr_t *a, int type)
{

	if (type < PTHREAD_MUTEX_NORMAL || type > PTHREAD_MUTEX_RECURSIVE)
		return EINVAL;
	a->ptma_private = (void *)(intptr_t)type;
	return 0;
}

int
pthread_mutexattr_getpshared(const pthread_mutexattr_t *a __unused, int *ps)
{

	*ps = PTHREAD_PROCESS_PRIVATE;
	return 0;
}

int
pthread_mutexattr_setpshared(pthread_mutexattr_t *a __unused, int ps)
{

	return ps == PTHREAD_PROCESS_PRIVATE ? 0 :
	    ps == PTHREAD_PROCESS_SHARED ? ENOSYS : EINVAL;
}

int
pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *a)
{

	memset(m, 0, sizeof(*m));
	m->ptm_magic = _PT_MUTEX_MAGIC;
	if (a != NULL)
		m->ptm_type = (unsigned char)(intptr_t)a->ptma_private;
	return 0;
}

int
pthread_mutex_destroy(pthread_mutex_t *m)
{

	return LOAD(&m->ptm_state) != 0 ? EBUSY : 0;
}

/* For the types that know their owner: is it us, and what then? */
static int
mutex_again(pthread_mutex_t *m, pthread_t self, int try)
{

	if (m->ptm_owner != self)
		return -1;
	if (m->ptm_type != PTHREAD_MUTEX_RECURSIVE)
		return try ? EBUSY : EDEADLK;
	if (m->ptm_recursed == ~0U)
		return EAGAIN;
	m->ptm_recursed++;
	return 0;
}

static int
mutex_lock(pthread_mutex_t *m, const struct timespec *until)
{
	pthread_t self;
	int r;

	if (__predict_true(m->ptm_type == PTHREAD_MUTEX_NORMAL))
		return lock_until(&m->ptm_state, CLOCK_REALTIME, until);

	self = pthread_self();
	if ((r = mutex_again(m, self, 0)) != -1)
		return r;
	if ((r = lock_until(&m->ptm_state, CLOCK_REALTIME, until)) == 0)
		m->ptm_owner = self;
	return r;
}

int
pthread_mutex_lock(pthread_mutex_t *m)
{

	return mutex_lock(m, NULL);
}

int
pthread_mutex_timedlock(pthread_mutex_t *m, const struct timespec *until)
{

	return mutex_lock(m, until);
}

int
pthread_mutex_trylock(pthread_mutex_t *m)
{
	pthread_t self = NULL;
	int r;

	if (m->ptm_type != PTHREAD_MUTEX_NORMAL) {
		self = pthread_self();
		if ((r = mutex_again(m, self, 1)) != -1)
			return r;
	}
	if (CAS(&m->ptm_state, 0, 1) != 0)
		return EBUSY;
	m->ptm_owner = self;
	return 0;
}

int
pthread_mutex_unlock(pthread_mutex_t *m)
{

	if (m->ptm_type != PTHREAD_MUTEX_NORMAL) {
		if (m->ptm_owner != pthread_self())
			return EPERM;
		if (m->ptm_recursed > 0) {
			m->ptm_recursed--;
			return 0;
		}
		m->ptm_owner = NULL;
	}
	pthread__unlock(&m->ptm_state);
	return 0;
}

/*---------------------------------------------------------------------------*
 *	condition variables						     *
 *---------------------------------------------------------------------------*/

/* ptc_seq changes with every signal, and a waiter sleeps only while it is what
 * it was before the mutex was released: a signal in between is not missed.
 */

int
pthread_condattr_init(pthread_condattr_t *a)
{

	a->ptca_magic = 0x44440004;
	a->ptca_private = (void *)(intptr_t)CLOCK_REALTIME;
	return 0;
}

int
pthread_condattr_destroy(pthread_condattr_t *a)
{

	a->ptca_magic = 0;
	return 0;
}

int
pthread_condattr_getclock(const pthread_condattr_t *a, clockid_t *clk)
{

	*clk = (clockid_t)(intptr_t)a->ptca_private;
	return 0;
}

int
pthread_condattr_setclock(pthread_condattr_t *a, clockid_t clk)
{

	if (clk != CLOCK_REALTIME && clk != CLOCK_MONOTONIC)
		return EINVAL;
	a->ptca_private = (void *)(intptr_t)clk;
	return 0;
}

int
pthread_condattr_getpshared(const pthread_condattr_t *a __unused, int *ps)
{

	*ps = PTHREAD_PROCESS_PRIVATE;
	return 0;
}

int
pthread_condattr_setpshared(pthread_condattr_t *a __unused, int ps)
{

	return ps == PTHREAD_PROCESS_PRIVATE ? 0 :
	    ps == PTHREAD_PROCESS_SHARED ? ENOSYS : EINVAL;
}

int
pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *a)
{

	memset(c, 0, sizeof(*c));
	c->ptc_magic = _PT_COND_MAGIC;
	c->ptc_private = a != NULL ? a->ptca_private :
	    (void *)(intptr_t)CLOCK_REALTIME;
	return 0;
}

/*
 * It may be destroyed as soon as its waiters have been woken, and they still
 * have a look at it on their way out: let them.
 */
int
pthread_cond_destroy(pthread_cond_t *c)
{

	while (LOAD(&c->ptc_waiters) != 0)
		(void)sched_yield();
	return 0;
}

int
pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m,
	const struct timespec *until)
{
	pthread_t self = pthread_self();
	int r, r2, seq;

	if (until != NULL && (until->tv_nsec < 0 ||
	    until->tv_nsec >= 1000000000))
		return EINVAL;
	if (m->ptm_type != PTHREAD_MUTEX_NORMAL && m->ptm_owner != self)
		return EPERM;

	pthread_testcancel();

	(void)ADD(&c->ptc_waiters, 1);
	seq = LOAD(&c->ptc_seq);
	(void)pthread_mutex_unlock(m);

	r = pthread__cwait(&c->ptc_seq, seq,
	    (clockid_t)(intptr_t)c->ptc_private, until);

	(void)ADD(&c->ptc_waiters, -1);
	if ((r2 = pthread_mutex_lock(m)) != 0)
		return r2;
	pthread_testcancel();
	/* A signal is as good as a wake for no reason. */
	return r == EINTR ? 0 : r;
}

int
pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m)
{

	return pthread_cond_timedwait(c, m, NULL);
}

static int
cond_wake(pthread_cond_t *c, int n)
{

	if (LOAD(&c->ptc_waiters) != 0) {
		(void)ADD(&c->ptc_seq, 1);
		pthread__wake(&c->ptc_seq, n);
	}
	return 0;
}

int
pthread_cond_signal(pthread_cond_t *c)
{

	return cond_wake(c, 1);
}

int
pthread_cond_broadcast(pthread_cond_t *c)
{

	return cond_wake(c, ALL);
}

/*---------------------------------------------------------------------------*
 *	read-write locks						     *
 *---------------------------------------------------------------------------*/

/* A writer that waits goes before readers that come later, except for one that
 * has a read lock already: it would wait for the writer, and that for it.
 */

int
pthread_rwlockattr_init(pthread_rwlockattr_t *a)
{

	a->ptra_magic = 0x99990909;
	a->ptra_private = NULL;
	return 0;
}

int
pthread_rwlockattr_destroy(pthread_rwlockattr_t *a)
{

	a->ptra_magic = 0;
	return 0;
}

int
pthread_rwlock_init(pthread_rwlock_t *l,
	const pthread_rwlockattr_t *a __unused)
{

	memset(l, 0, sizeof(*l));
	l->ptr_magic = _PT_RWLOCK_MAGIC;
	return 0;
}

int
pthread_rwlock_destroy(pthread_rwlock_t *l)
{

	return l->ptr_owner != NULL || l->ptr_nreaders != 0 ? EBUSY : 0;
}

static int
rw_lock(pthread_rwlock_t *l, int write, int try, const struct timespec *until)
{
	pthread_t self = pthread_self();
	int r = 0, seq, *waiters;

	waiters = write ? &l->ptr_wwaiters : &l->ptr_rwaiters;

	pthread__lock(&l->ptr_lock);
	for (;;) {
		if (l->ptr_owner == NULL && (write ? l->ptr_nreaders == 0 :
		    l->ptr_wwaiters == 0 || self->pt_rdlocks > 0)) {
			if (write)
				l->ptr_owner = self;
			else {
				l->ptr_nreaders++;
				self->pt_rdlocks++;
			}
			r = 0;
			break;
		}
		if (try)
			r = EBUSY;
		else if (l->ptr_owner == self)
			r = EDEADLK;
		if (r == ETIMEDOUT || r == EINVAL || r == EBUSY ||
		    r == EDEADLK)
			break;
		seq = l->ptr_seq;
		(*waiters)++;
		pthread__unlock(&l->ptr_lock);
		r = pthread__wait(&l->ptr_seq, seq, CLOCK_REALTIME, until);
		pthread__lock(&l->ptr_lock);
		(*waiters)--;
	}
	/* Readers may have held back for a writer that has given up. */
	if (write && r != 0 && !try && l->ptr_wwaiters == 0 &&
	    l->ptr_rwaiters > 0) {
		l->ptr_seq++;
		pthread__wake(&l->ptr_seq, ALL);
	}
	pthread__unlock(&l->ptr_lock);
	return r;
}

int
pthread_rwlock_rdlock(pthread_rwlock_t *l)
{

	return rw_lock(l, 0, 0, NULL);
}

int
pthread_rwlock_tryrdlock(pthread_rwlock_t *l)
{

	return rw_lock(l, 0, 1, NULL);
}

int
pthread_rwlock_timedrdlock(pthread_rwlock_t *l, const struct timespec *until)
{

	return rw_lock(l, 0, 0, until);
}

int
pthread_rwlock_wrlock(pthread_rwlock_t *l)
{

	return rw_lock(l, 1, 0, NULL);
}

int
pthread_rwlock_trywrlock(pthread_rwlock_t *l)
{

	return rw_lock(l, 1, 1, NULL);
}

int
pthread_rwlock_timedwrlock(pthread_rwlock_t *l, const struct timespec *until)
{

	return rw_lock(l, 1, 0, until);
}

int
pthread_rwlock_unlock(pthread_rwlock_t *l)
{
	pthread_t self = pthread_self();
	int r = 0;

	pthread__lock(&l->ptr_lock);
	if (l->ptr_owner != NULL) {
		if (l->ptr_owner == self)
			l->ptr_owner = NULL;
		else
			r = EPERM;
	} else if (l->ptr_nreaders > 0) {
		l->ptr_nreaders--;
		if (self->pt_rdlocks > 0)
			self->pt_rdlocks--;
	} else
		r = EPERM;
	if (r == 0 && l->ptr_nreaders == 0 &&
	    l->ptr_wwaiters + l->ptr_rwaiters > 0) {
		l->ptr_seq++;
		pthread__wake(&l->ptr_seq, ALL);
	}
	pthread__unlock(&l->ptr_lock);
	return r;
}

/*---------------------------------------------------------------------------*
 *	barriers and spin locks						     *
 *---------------------------------------------------------------------------*/

int
pthread_barrierattr_init(pthread_barrierattr_t *a)
{

	a->ptba_magic = 0x88880808;
	a->ptba_private = NULL;
	return 0;
}

int
pthread_barrierattr_destroy(pthread_barrierattr_t *a)
{

	a->ptba_magic = 0;
	return 0;
}

int
pthread_barrier_init(pthread_barrier_t *b,
	const pthread_barrierattr_t *a __unused, unsigned count)
{

	if (count == 0)
		return EINVAL;
	memset(b, 0, sizeof(*b));
	b->ptb_magic = 0x88880008;
	b->ptb_initcount = count;
	return 0;
}

/* As with a condition variable: wait for the ones that are leaving. */
int
pthread_barrier_destroy(pthread_barrier_t *b)
{
	unsigned leaving;

	for (;;) {
		pthread__lock(&b->ptb_lock);
		leaving = (unsigned)(uintptr_t)b->ptb_private;
		if (leaving == 0 && b->ptb_curcount != 0) {
			pthread__unlock(&b->ptb_lock);
			return EBUSY;
		}
		pthread__unlock(&b->ptb_lock);
		if (leaving == 0)
			return 0;
		(void)sched_yield();
	}
}

int
pthread_barrier_wait(pthread_barrier_t *b)
{
	int seq;

	pthread__lock(&b->ptb_lock);
	seq = b->ptb_seq;
	if (++b->ptb_curcount == b->ptb_initcount) {
		b->ptb_private = (void *)((uintptr_t)b->ptb_private +
		    b->ptb_curcount - 1);
		b->ptb_curcount = 0;
		STORE(&b->ptb_seq, seq + 1);
		pthread__wake(&b->ptb_seq, ALL);
		pthread__unlock(&b->ptb_lock);
		return PTHREAD_BARRIER_SERIAL_THREAD;
	}
	pthread__unlock(&b->ptb_lock);

	while (LOAD(&b->ptb_seq) == seq)
		(void)pthread__wait(&b->ptb_seq, seq, CLOCK_MONOTONIC, NULL);

	pthread__lock(&b->ptb_lock);
	b->ptb_private = (void *)((uintptr_t)b->ptb_private - 1);
	pthread__unlock(&b->ptb_lock);
	return 0;
}

int
pthread_spin_init(pthread_spinlock_t *l, int pshared __unused)
{

	l->pts_magic = 0x77770007;
	l->pts_spin = 0;
	l->pts_flags = 0;
	return 0;
}

int
pthread_spin_destroy(pthread_spinlock_t *l)
{

	return LOAD(&l->pts_spin) != 0 ? EBUSY : 0;
}

int
pthread_spin_trylock(pthread_spinlock_t *l)
{

	return CAS(&l->pts_spin, 0, 1) == 0 ? 0 : EBUSY;
}

int
pthread_spin_lock(pthread_spinlock_t *l)
{
	int i = 0;

	while (CAS(&l->pts_spin, 0, 1) != 0) {
		/* With one CPU the holder cannot run while we do this. */
		if (++i % 1000 == 0)
			(void)sched_yield();
		else
			spin_pause();
	}
	return 0;
}

int
pthread_spin_unlock(pthread_spinlock_t *l)
{

	STORE(&l->pts_spin, 0);
	return 0;
}

/*---------------------------------------------------------------------------*
 *	once								     *
 *---------------------------------------------------------------------------*/

static void
once_cleanup(void *m)
{

	(void)pthread_mutex_unlock(m);
}

int
pthread_once(pthread_once_t *o, void (*func)(void))
{

	if (__atomic_load_n(&o->pto_done, __ATOMIC_ACQUIRE))
		return 0;

	(void)pthread_mutex_lock(&o->pto_mutex);
	pthread_cleanup_push(once_cleanup, &o->pto_mutex);
	if (o->pto_done == 0) {
		func();
		__atomic_store_n(&o->pto_done, 1, __ATOMIC_RELEASE);
	}
	pthread_cleanup_pop(1);
	return 0;
}

/*---------------------------------------------------------------------------*
 *	for libc							     *
 *---------------------------------------------------------------------------*/

__strong_alias(__libc_mutex_init,pthread_mutex_init)
__strong_alias(__libc_mutex_lock,pthread_mutex_lock)
__strong_alias(__libc_mutex_trylock,pthread_mutex_trylock)
__strong_alias(__libc_mutex_unlock,pthread_mutex_unlock)
__strong_alias(__libc_mutex_destroy,pthread_mutex_destroy)
__strong_alias(__libc_mutexattr_init,pthread_mutexattr_init)
__strong_alias(__libc_mutexattr_destroy,pthread_mutexattr_destroy)
__strong_alias(__libc_mutexattr_settype,pthread_mutexattr_settype)
__strong_alias(__libc_cond_init,pthread_cond_init)
__strong_alias(__libc_cond_signal,pthread_cond_signal)
__strong_alias(__libc_cond_broadcast,pthread_cond_broadcast)
__strong_alias(__libc_cond_wait,pthread_cond_wait)
__strong_alias(__libc_cond_timedwait,pthread_cond_timedwait)
__strong_alias(__libc_cond_destroy,pthread_cond_destroy)
__strong_alias(__libc_rwlock_init,pthread_rwlock_init)
__strong_alias(__libc_rwlock_rdlock,pthread_rwlock_rdlock)
__strong_alias(__libc_rwlock_wrlock,pthread_rwlock_wrlock)
__strong_alias(__libc_rwlock_tryrdlock,pthread_rwlock_tryrdlock)
__strong_alias(__libc_rwlock_trywrlock,pthread_rwlock_trywrlock)
__strong_alias(__libc_rwlock_unlock,pthread_rwlock_unlock)
__strong_alias(__libc_rwlock_destroy,pthread_rwlock_destroy)
__strong_alias(__libc_thr_once,pthread_once)
