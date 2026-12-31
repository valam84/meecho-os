/*
 * POSIX threads: one kernel thread (<lwp.h>) each.  Programs that use this
 * are linked with -lpthread.
 *
 * The graphics stack has another <pthread.h>, in /usr/include/gfxcompat, for
 * libmthread's user-level threads; a program uses one or the other.
 */
#ifndef _PTHREAD_H_
#define _PTHREAD_H_

#include <sys/cdefs.h>
#include <pthread_types.h>
#include <sched.h>
#include <signal.h>
#include <time.h>

#define	PTHREAD_CREATE_JOINABLE		0
#define	PTHREAD_CREATE_DETACHED		1

#define	PTHREAD_INHERIT_SCHED		0
#define	PTHREAD_EXPLICIT_SCHED		1

#define	PTHREAD_SCOPE_PROCESS		0
#define	PTHREAD_SCOPE_SYSTEM		1

#define	PTHREAD_PROCESS_PRIVATE		0
#define	PTHREAD_PROCESS_SHARED		1	/* not supported */

#define	PTHREAD_CANCEL_DEFERRED		0
#define	PTHREAD_CANCEL_ASYNCHRONOUS	1
#define	PTHREAD_CANCEL_ENABLE		0
#define	PTHREAD_CANCEL_DISABLE		1
#define	PTHREAD_CANCELED		((void *)1)

#define	PTHREAD_MUTEX_NORMAL		0
#define	PTHREAD_MUTEX_ERRORCHECK	1
#define	PTHREAD_MUTEX_RECURSIVE		2
#define	PTHREAD_MUTEX_DEFAULT		PTHREAD_MUTEX_NORMAL

#define	PTHREAD_PRIO_NONE		0

#define	PTHREAD_BARRIER_SERIAL_THREAD	1234567

#define	PTHREAD_DESTRUCTOR_ITERATIONS	4
#define	PTHREAD_KEYS_MAX		256
#ifndef PTHREAD_STACK_MIN
#define	PTHREAD_STACK_MIN		16384
#endif
#ifndef PTHREAD_THREADS_MAX
#define	PTHREAD_THREADS_MAX		200
#endif
#define	PTHREAD_MAX_NAMELEN_NP		32

#define	PTHREAD_MUTEX_INITIALIZER					\
	{ _PT_MUTEX_MAGIC, 0, { 0, 0, 0 }, 0, 0, NULL, NULL, 0, NULL }
#define	PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP				\
	{ _PT_MUTEX_MAGIC, PTHREAD_MUTEX_RECURSIVE, { 0, 0, 0 }, 0, 0,	\
	  NULL, NULL, 0, NULL }
#define	PTHREAD_COND_INITIALIZER					\
	{ _PT_COND_MAGIC, { 0, 0, 0, 0 }, 0, 0, { NULL, NULL }, NULL }
#define	PTHREAD_RWLOCK_INITIALIZER					\
	{ _PT_RWLOCK_MAGIC, { 0, 0, 0, 0 }, 0, 0, 0, 0, 0, 0,		\
	  { NULL, NULL }, NULL, NULL }
#define	PTHREAD_ONCE_INIT	{ PTHREAD_MUTEX_INITIALIZER, 0 }

struct _pthread_cleanup {
	void			(*func)(void *);
	void			*arg;
	struct _pthread_cleanup	*next;
};

#define	pthread_cleanup_push(f, a) {					\
	struct _pthread_cleanup __pt_cleanup;				\
	_pthread_cleanup_push(&__pt_cleanup, (f), (a));
#define	pthread_cleanup_pop(ex)						\
	_pthread_cleanup_pop(&__pt_cleanup, (ex)); }

__BEGIN_DECLS
int	pthread_create(pthread_t *, const pthread_attr_t *,
	    void *(*)(void *), void *);
void	pthread_exit(void *) __dead;
int	pthread_join(pthread_t, void **);
int	pthread_detach(pthread_t);
pthread_t pthread_self(void);
int	pthread_equal(pthread_t, pthread_t);
int	pthread_kill(pthread_t, int);
int	pthread_sigmask(int, const sigset_t *, sigset_t *);
int	pthread_once(pthread_once_t *, void (*)(void));
int	pthread_atfork(void (*)(void), void (*)(void), void (*)(void));

int	pthread_cancel(pthread_t);
int	pthread_setcancelstate(int, int *);
int	pthread_setcanceltype(int, int *);
void	pthread_testcancel(void);
void	_pthread_cleanup_push(struct _pthread_cleanup *, void (*)(void *),
	    void *);
void	_pthread_cleanup_pop(struct _pthread_cleanup *, int);

int	pthread_attr_init(pthread_attr_t *);
int	pthread_attr_destroy(pthread_attr_t *);
int	pthread_attr_getdetachstate(const pthread_attr_t *, int *);
int	pthread_attr_setdetachstate(pthread_attr_t *, int);
int	pthread_attr_getguardsize(const pthread_attr_t *, size_t *);
int	pthread_attr_setguardsize(pthread_attr_t *, size_t);
int	pthread_attr_getinheritsched(const pthread_attr_t *, int *);
int	pthread_attr_setinheritsched(pthread_attr_t *, int);
int	pthread_attr_getschedparam(const pthread_attr_t *,
	    struct sched_param *);
int	pthread_attr_setschedparam(pthread_attr_t *,
	    const struct sched_param *);
int	pthread_attr_getschedpolicy(const pthread_attr_t *, int *);
int	pthread_attr_setschedpolicy(pthread_attr_t *, int);
int	pthread_attr_getscope(const pthread_attr_t *, int *);
int	pthread_attr_setscope(pthread_attr_t *, int);
int	pthread_attr_getstack(const pthread_attr_t *, void **, size_t *);
int	pthread_attr_setstack(pthread_attr_t *, void *, size_t);
int	pthread_attr_getstacksize(const pthread_attr_t *, size_t *);
int	pthread_attr_setstacksize(pthread_attr_t *, size_t);
int	pthread_attr_getstackaddr(const pthread_attr_t *, void **);
int	pthread_attr_setstackaddr(pthread_attr_t *, void *);

int	pthread_mutex_init(pthread_mutex_t *, const pthread_mutexattr_t *);
int	pthread_mutex_destroy(pthread_mutex_t *);
int	pthread_mutex_lock(pthread_mutex_t *);
int	pthread_mutex_trylock(pthread_mutex_t *);
int	pthread_mutex_timedlock(pthread_mutex_t *, const struct timespec *);
int	pthread_mutex_unlock(pthread_mutex_t *);
int	pthread_mutexattr_init(pthread_mutexattr_t *);
int	pthread_mutexattr_destroy(pthread_mutexattr_t *);
int	pthread_mutexattr_gettype(const pthread_mutexattr_t *, int *);
int	pthread_mutexattr_settype(pthread_mutexattr_t *, int);
int	pthread_mutexattr_getpshared(const pthread_mutexattr_t *, int *);
int	pthread_mutexattr_setpshared(pthread_mutexattr_t *, int);

int	pthread_cond_init(pthread_cond_t *, const pthread_condattr_t *);
int	pthread_cond_destroy(pthread_cond_t *);
int	pthread_cond_wait(pthread_cond_t *, pthread_mutex_t *);
int	pthread_cond_timedwait(pthread_cond_t *, pthread_mutex_t *,
	    const struct timespec *);
int	pthread_cond_signal(pthread_cond_t *);
int	pthread_cond_broadcast(pthread_cond_t *);
int	pthread_condattr_init(pthread_condattr_t *);
int	pthread_condattr_destroy(pthread_condattr_t *);
int	pthread_condattr_getclock(const pthread_condattr_t *, clockid_t *);
int	pthread_condattr_setclock(pthread_condattr_t *, clockid_t);
int	pthread_condattr_getpshared(const pthread_condattr_t *, int *);
int	pthread_condattr_setpshared(pthread_condattr_t *, int);

int	pthread_rwlock_init(pthread_rwlock_t *, const pthread_rwlockattr_t *);
int	pthread_rwlock_destroy(pthread_rwlock_t *);
int	pthread_rwlock_rdlock(pthread_rwlock_t *);
int	pthread_rwlock_tryrdlock(pthread_rwlock_t *);
int	pthread_rwlock_timedrdlock(pthread_rwlock_t *,
	    const struct timespec *);
int	pthread_rwlock_wrlock(pthread_rwlock_t *);
int	pthread_rwlock_trywrlock(pthread_rwlock_t *);
int	pthread_rwlock_timedwrlock(pthread_rwlock_t *,
	    const struct timespec *);
int	pthread_rwlock_unlock(pthread_rwlock_t *);
int	pthread_rwlockattr_init(pthread_rwlockattr_t *);
int	pthread_rwlockattr_destroy(pthread_rwlockattr_t *);

int	pthread_barrier_init(pthread_barrier_t *,
	    const pthread_barrierattr_t *, unsigned);
int	pthread_barrier_destroy(pthread_barrier_t *);
int	pthread_barrier_wait(pthread_barrier_t *);
int	pthread_barrierattr_init(pthread_barrierattr_t *);
int	pthread_barrierattr_destroy(pthread_barrierattr_t *);

int	pthread_spin_init(pthread_spinlock_t *, int);
int	pthread_spin_destroy(pthread_spinlock_t *);
int	pthread_spin_lock(pthread_spinlock_t *);
int	pthread_spin_trylock(pthread_spinlock_t *);
int	pthread_spin_unlock(pthread_spinlock_t *);

int	pthread_key_create(pthread_key_t *, void (*)(void *));
int	pthread_key_delete(pthread_key_t);
int	pthread_setspecific(pthread_key_t, const void *);
void	*pthread_getspecific(pthread_key_t);

int	pthread_getschedparam(pthread_t, int *, struct sched_param *);
int	pthread_setschedparam(pthread_t, int, const struct sched_param *);
int	pthread_setschedprio(pthread_t, int);
int	pthread_getcpuclockid(pthread_t, clockid_t *);
int	pthread_getconcurrency(void);
int	pthread_setconcurrency(int);

#if defined(_NETBSD_SOURCE)
int	pthread_attr_get_np(pthread_t, pthread_attr_t *);
int	pthread_getattr_np(pthread_t, pthread_attr_t *);
int	pthread_attr_getname_np(const pthread_attr_t *, char *, size_t,
	    void **);
int	pthread_attr_setname_np(pthread_attr_t *, const char *, void *);
int	pthread_getname_np(pthread_t, char *, size_t);
int	pthread_setname_np(pthread_t, const char *, void *);
#endif
__END_DECLS

#endif /* !_PTHREAD_H_ */
