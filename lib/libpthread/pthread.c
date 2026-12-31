/*
 * POSIX threads: starting, ending and waiting for them, their attributes and
 * thread-specific data.  pthread_sync.c has the locks.
 *
 * A thread is one of the kernel's (<lwp.h>).  Its descriptor, 'struct
 * __pthread_st', is allocated apart from its stack and is on a list for as
 * long as somebody may still ask about the thread.  Nobody can free the stack
 * it runs on, so a detached thread leaves itself on a list of the dead, and the
 * next pthread_create() buries it.
 *
 * What is not there: PTHREAD_PROCESS_SHARED (a futex is private to its
 * process), priorities, and cancellation inside system calls.  A thread that
 * was cancelled ends in pthread_testcancel() or in a wait of this library, so a
 * thread that sits in read() ends when that returns and it next comes by one.
 */
#include <sys/cdefs.h>

#include "pthread_int.h"

#include <sys/mman.h>
#include <sys/param.h>
#include <sys/time.h>

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>

#define STACKSIZE	(2UL * 1024 * 1024)	/* pages come when touched */
#define PT_PAGE		((size_t)4096)
#define GUARDSIZE	PT_PAGE

extern int __isthreaded;

struct tls_tcb *_rtld_tls_allocate(void);
void	_rtld_tls_free(struct tls_tcb *);

static struct __pthread_st pthread__first;
static __thread pthread_t pthread__me;

/* The threads that are not buried yet, how many of them still run, and those
 * that nobody will wait for.  All under pthread__listlock.
 */
volatile int pthread__listlock;
static LIST_HEAD(, __pthread_st) allthreads =
    LIST_HEAD_INITIALIZER(allthreads);
static SLIST_HEAD(, __pthread_st) dead = SLIST_HEAD_INITIALIZER(dead);
static int nrunning = 1;

static volatile int keylock;
static struct {
	int	used;
	void	(*dtor)(void *);
} keys[PTHREAD_KEYS_MAX];

/*---------------------------------------------------------------------------*
 *	who is who							     *
 *---------------------------------------------------------------------------*/

/* The first thread has no descriptor until it asks for it. */
static __noinline pthread_t
first_thread(void)
{
	pthread_t t = &pthread__first;

	t->pt_magic = PT_MAGIC;
	t->pt_main = 1;
	t->pt_lid = _lwp_self();
	LIST_INSERT_HEAD(&allthreads, t, pt_list);
	pthread__me = t;
	return t;
}

pthread_t
pthread_self(void)
{
	pthread_t t = pthread__me;

	return __predict_true(t != NULL) ? t : first_thread();
}

int
pthread_equal(pthread_t a, pthread_t b)
{

	return a == b;
}

/* With the list locked: is this a thread? */
static int
exists(pthread_t t)
{
	pthread_t p;

	LIST_FOREACH(p, &allthreads, pt_list)
		if (p == t)
			return 1;
	return 0;
}

pthread_t
pthread__find(lwpid_t lid)
{
	pthread_t p;

	LIST_FOREACH(p, &allthreads, pt_list)
		if (p->pt_lid == lid && p->pt_state != PT_DONE)
			return p;
	return NULL;
}

/*---------------------------------------------------------------------------*
 *	fork								     *
 *---------------------------------------------------------------------------*/

static void
fork_prepare(void)
{

	pthread__lock(&pthread__listlock);
	pthread__lock(&keylock);
}

static void
fork_parent(void)
{

	pthread__unlock(&keylock);
	pthread__unlock(&pthread__listlock);
}

/* The child has one thread, the one that called fork().  The stacks of the
 * others are there still, and it could not use the memory for long: a child of
 * a process with threads is about to exec.
 */
static void
fork_child(void)
{
	pthread_t self = pthread_self();

	pthread__listlock = keylock = 0;
	LIST_INIT(&allthreads);
	SLIST_INIT(&dead);
	LIST_INSERT_HEAD(&allthreads, self, pt_list);
	self->pt_lid = _lwp_self();
	nrunning = 1;
}

/*---------------------------------------------------------------------------*
 *	beginning and end						     *
 *---------------------------------------------------------------------------*/

/* The thread is done and off the list: free all that it had. */
static void
bury(pthread_t t)
{

	if (t->pt_main)
		return;
	/* It said so just before its last call to the system. */
	while (_lwp_wait(t->pt_lid, NULL) != 0 && errno == EINTR)
		;
	if (t->pt_map != NULL)
		(void)munmap(t->pt_map, t->pt_maplen);
	_rtld_tls_free(t->pt_tcb);
	free(t);
}

static void
bury_dead(void)
{
	pthread_t t;

	for (;;) {
		pthread__lock(&pthread__listlock);
		if ((t = SLIST_FIRST(&dead)) != NULL) {
			SLIST_REMOVE_HEAD(&dead, pt_dead);
			LIST_REMOVE(t, pt_list);
		}
		pthread__unlock(&pthread__listlock);
		if (t == NULL)
			return;
		bury(t);
	}
}

struct start {
	pthread_t	thread;
	sigset_t	mask;
	volatile int	taken;
};

static void
trampoline(void *arg)
{
	struct start *s = arg;
	pthread_t self = s->thread;
	sigset_t mask = s->mask;

	pthread__me = self;
	STORE(&s->taken, 1);
	pthread__wake(&s->taken, 1);
	/* 's' is gone from here on. */

	(void)sigprocmask(SIG_SETMASK, &mask, NULL);
	pthread_exit(self->pt_func(self->pt_arg));
}

struct attr {
	size_t	stacksize;
	size_t	guardsize;
	void	*stack;
	int	inherit;
	int	scope;
	char	name[PTHREAD_MAX_NAMELEN_NP];
};

static const struct attr default_attr = {
	.stacksize = STACKSIZE, .guardsize = GUARDSIZE,
	.scope = PTHREAD_SCOPE_SYSTEM
};

static const struct attr *
attr_of(const pthread_attr_t *a)
{

	return a != NULL && a->pta_private != NULL ? a->pta_private :
	    &default_attr;
}

int
pthread_create(pthread_t *new, const pthread_attr_t *a,
	void *(*func)(void *), void *arg)
{
	const struct attr *at = attr_of(a);
	pthread_t t, self = pthread_self();
	struct start s;
	sigset_t all;
	ucontext_t uc;
	int r;

	if (!__isthreaded) {
		if ((r = pthread_atfork(fork_prepare, fork_parent,
		    fork_child)) != 0)
			return r;
		__isthreaded = 1;
	}
	(void)self;
	bury_dead();

	if ((t = calloc(1, sizeof(*t))) == NULL)
		return EAGAIN;
	t->pt_magic = PT_MAGIC;
	t->pt_func = func;
	t->pt_arg = arg;
	t->pt_state = a != NULL && (a->pta_flags & PTHREAD_CREATE_DETACHED) ?
	    PT_DETACHED : PT_JOINABLE;
	(void)strlcpy(t->pt_name, at->name, sizeof(t->pt_name));

	t->pt_stacksize = at->stacksize;
	if ((t->pt_stack = at->stack) == NULL) {
		t->pt_stacksize = roundup2(at->stacksize, PT_PAGE);
		t->pt_guardsize = roundup2(at->guardsize, PT_PAGE);
		t->pt_maplen = t->pt_stacksize + t->pt_guardsize;
		t->pt_map = mmap(NULL, t->pt_maplen, PROT_READ | PROT_WRITE,
		    MAP_ANON | MAP_PRIVATE, -1, 0);
		if (t->pt_map == MAP_FAILED) {
			free(t);
			return EAGAIN;
		}
		t->pt_stack = (char *)t->pt_map + t->pt_guardsize;
		/* Pages cannot be protected, but they can be missing.  Then
		 * they are not ours any more, and may become somebody's: the
		 * system maps from the top down and fills holes, so a guard
		 * may be lost to a small mapping later.
		 */
		if (t->pt_guardsize > 0 &&
		    munmap(t->pt_map, t->pt_guardsize) == 0) {
			t->pt_map = t->pt_stack;
			t->pt_maplen = t->pt_stacksize;
		}
	}
	t->pt_tcb = _rtld_tls_allocate();

	/* No signal before the new thread knows who it is. */
	s.thread = t;
	s.taken = 0;
	(void)sigfillset(&all);
	(void)sigprocmask(SIG_SETMASK, &all, &s.mask);

	memset(&uc, 0, sizeof(uc));
	(void)getcontext(&uc);
	_lwp_makecontext(&uc, trampoline, &s, t->pt_tcb, t->pt_stack,
	    t->pt_stacksize);

	/* It is on the list before anybody can hear of it. */
	pthread__lock(&pthread__listlock);
	if (_lwp_create(&uc, 0, &t->pt_lid) != 0) {
		r = errno;
		pthread__unlock(&pthread__listlock);
		(void)sigprocmask(SIG_SETMASK, &s.mask, NULL);
		if (t->pt_map != NULL)
			(void)munmap(t->pt_map, t->pt_maplen);
		_rtld_tls_free(t->pt_tcb);
		free(t);
		return r == ENOMEM ? EAGAIN : r;
	}
	LIST_INSERT_HEAD(&allthreads, t, pt_list);
	nrunning++;
	*new = t;
	pthread__unlock(&pthread__listlock);

	/* Let it take what is on our stack. */
	while (LOAD(&s.taken) == 0)
		(void)pthread__wait(&s.taken, 0, CLOCK_MONOTONIC, NULL);
	(void)sigprocmask(SIG_SETMASK, &s.mask, NULL);
	return 0;
}

static void
run_tsd_dtors(pthread_t self)
{
	void (*dtor)(void *);
	void *v;
	int i, n, again = 1;

	for (n = 0; again && n < PTHREAD_DESTRUCTOR_ITERATIONS; n++) {
		again = 0;
		for (i = 0; i < self->pt_tsdused; i++) {
			if ((v = self->pt_tsd[i]) == NULL)
				continue;
			pthread__lock(&keylock);
			dtor = keys[i].used ? keys[i].dtor : NULL;
			pthread__unlock(&keylock);
			self->pt_tsd[i] = NULL;
			if (dtor != NULL) {
				dtor(v);
				again = 1;
			}
		}
	}
}

void
pthread_exit(void *retval)
{
	pthread_t self = pthread_self();
	struct _pthread_cleanup *c;
	sigset_t all;
	int last;

	self->pt_exiting = 1;
	while ((c = self->pt_cleanup) != NULL) {
		self->pt_cleanup = c->next;
		c->func(c->arg);
	}
	run_tsd_dtors(self);

	/* A handler that ran from here on might find us half gone. */
	(void)sigfillset(&all);
	(void)sigprocmask(SIG_SETMASK, &all, NULL);

	pthread__lock(&pthread__listlock);
	last = --nrunning == 0;
	pthread__unlock(&pthread__listlock);
	if (last)
		exit(0);

	self->pt_retval = retval;
	if (CAS(&self->pt_state, PT_JOINABLE, PT_DONE) == PT_JOINABLE) {
		/* It may be joined and freed at once, but for the stack we are
		 * on: that waits for _lwp_exit().
		 */
		pthread__wake(&self->pt_state, 0x7fffffff);
	} else {
		pthread__lock(&pthread__listlock);
		SLIST_INSERT_HEAD(&dead, self, pt_dead);
		pthread__unlock(&pthread__listlock);
	}
	for (;;)
		(void)_lwp_exit();
}

int
pthread_join(pthread_t t, void **retval)
{
	int ok, state;

	if (t == pthread_self())
		return EDEADLK;
	pthread__lock(&pthread__listlock);
	ok = exists(t);
	pthread__unlock(&pthread__listlock);
	if (!ok)
		return ESRCH;

	pthread_testcancel();
	while ((state = LOAD(&t->pt_state)) == PT_JOINABLE) {
		(void)pthread__cwait(&t->pt_state, state, CLOCK_MONOTONIC,
		    NULL);
		pthread_testcancel();
	}
	if (state == PT_DETACHED)
		return EINVAL;

	pthread__lock(&pthread__listlock);
	LIST_REMOVE(t, pt_list);
	pthread__unlock(&pthread__listlock);
	if (retval != NULL)
		*retval = t->pt_retval;
	bury(t);
	return 0;
}

int
pthread_detach(pthread_t t)
{
	int state;

	pthread__lock(&pthread__listlock);
	if (!exists(t)) {
		pthread__unlock(&pthread__listlock);
		return ESRCH;
	}
	state = CAS(&t->pt_state, PT_JOINABLE, PT_DETACHED);
	if (state == PT_DONE)
		LIST_REMOVE(t, pt_list);
	pthread__unlock(&pthread__listlock);
	if (state == PT_DONE)
		bury(t);
	return state == PT_DETACHED ? EINVAL : 0;
}

/*---------------------------------------------------------------------------*
 *	signals and cancellation					     *
 *---------------------------------------------------------------------------*/

int
pthread_kill(pthread_t t, int sig)
{
	int r, saved = errno;

	pthread__lock(&pthread__listlock);
	if (!exists(t) || LOAD(&t->pt_state) == PT_DONE)
		r = ESRCH;
	else
		r = _lwp_kill(t->pt_lid, sig) == 0 ? 0 : errno;
	pthread__unlock(&pthread__listlock);
	errno = saved;
	return r;
}

#undef pthread_sigmask
int	pthread__sigmask(int, const sigset_t *, sigset_t *);

int
pthread__sigmask(int how, const sigset_t *set, sigset_t *old)
{
	int r, saved = errno;

	r = sigprocmask(how, set, old) == 0 ? 0 : errno;
	errno = saved;
	return r;
}

int
pthread_cancel(pthread_t t)
{
	static const struct timespec ms = { 0, 1000000 };
	volatile int *p;
	int r = 0;

	pthread__lock(&pthread__listlock);
	if (!exists(t))
		r = ESRCH;
	else {
		STORE(&t->pt_cancelled, 1);
		while (t != pthread_self() &&
		    (p = LOAD(&t->pt_waiton)) != NULL) {
			pthread__wake(p, 0x7fffffff);
			(void)sched_yield();
			if (LOAD(&t->pt_waiton) == p)
				(void)nanosleep(&ms, NULL);
		}
	}
	pthread__unlock(&pthread__listlock);
	return r;
}

void
pthread_testcancel(void)
{
	pthread_t self = pthread_self();

	if (__predict_false(PT_CANCELLED(self)))
		pthread_exit(PTHREAD_CANCELED);
}

int
pthread_setcancelstate(int state, int *old)
{
	pthread_t self = pthread_self();

	if (state != PTHREAD_CANCEL_ENABLE && state != PTHREAD_CANCEL_DISABLE)
		return EINVAL;
	if (old != NULL)
		*old = self->pt_canceloff;
	self->pt_canceloff = state;
	return 0;
}

int
pthread_setcanceltype(int type, int *old)
{
	pthread_t self = pthread_self();

	if (type != PTHREAD_CANCEL_DEFERRED &&
	    type != PTHREAD_CANCEL_ASYNCHRONOUS)
		return EINVAL;
	if (old != NULL)
		*old = self->pt_cancelasync;
	self->pt_cancelasync = type;
	return 0;
}

void
_pthread_cleanup_push(struct _pthread_cleanup *c, void (*func)(void *),
	void *arg)
{
	pthread_t self = pthread_self();

	c->func = func;
	c->arg = arg;
	c->next = self->pt_cleanup;
	self->pt_cleanup = c;
}

void
_pthread_cleanup_pop(struct _pthread_cleanup *c, int execute)
{

	pthread_self()->pt_cleanup = c->next;
	if (execute)
		c->func(c->arg);
}

/*---------------------------------------------------------------------------*
 *	thread-specific data						     *
 *---------------------------------------------------------------------------*/

int
pthread_key_create(pthread_key_t *key, void (*dtor)(void *))
{
	int i, r = EAGAIN;

	/* Zero is not given out: programs take it for "no key yet". */
	pthread__lock(&keylock);
	for (i = 1; i < PTHREAD_KEYS_MAX; i++) {
		if (!keys[i].used) {
			keys[i].used = 1;
			keys[i].dtor = dtor;
			*key = i;
			r = 0;
			break;
		}
	}
	pthread__unlock(&keylock);
	return r;
}

int
pthread_key_delete(pthread_key_t key)
{
	pthread_t t;

	if (key <= 0 || key >= PTHREAD_KEYS_MAX || !keys[key].used)
		return EINVAL;

	/* The next to get this key must not find our values. */
	pthread__lock(&pthread__listlock);
	LIST_FOREACH(t, &allthreads, pt_list)
		t->pt_tsd[key] = NULL;
	pthread__unlock(&pthread__listlock);

	pthread__lock(&keylock);
	keys[key].used = 0;
	keys[key].dtor = NULL;
	pthread__unlock(&keylock);
	return 0;
}

int
pthread_setspecific(pthread_key_t key, const void *value)
{
	pthread_t self = pthread_self();

	if (key <= 0 || key >= PTHREAD_KEYS_MAX || !keys[key].used)
		return EINVAL;
	self->pt_tsd[key] = __UNCONST(value);
	if (key >= self->pt_tsdused)
		self->pt_tsdused = key + 1;
	return 0;
}

void *
pthread_getspecific(pthread_key_t key)
{

	if (key <= 0 || key >= PTHREAD_KEYS_MAX)
		return NULL;
	return pthread_self()->pt_tsd[key];
}

/*---------------------------------------------------------------------------*
 *	attributes							     *
 *---------------------------------------------------------------------------*/

/* Most are never changed, and then have nothing allocated. */
static struct attr *
attr_change(pthread_attr_t *a)
{
	struct attr *at;

	if (a->pta_private == NULL && (at = malloc(sizeof(*at))) != NULL) {
		*at = default_attr;
		a->pta_private = at;
	}
	return a->pta_private;
}

int
pthread_attr_init(pthread_attr_t *a)
{

	a->pta_magic = 0x22220002;
	a->pta_flags = 0;
	a->pta_private = NULL;
	return 0;
}

int
pthread_attr_destroy(pthread_attr_t *a)
{

	free(a->pta_private);
	a->pta_private = NULL;
	a->pta_magic = 0;
	return 0;
}

int
pthread_attr_getdetachstate(const pthread_attr_t *a, int *state)
{

	*state = a->pta_flags & PTHREAD_CREATE_DETACHED;
	return 0;
}

int
pthread_attr_setdetachstate(pthread_attr_t *a, int state)
{

	if (state != PTHREAD_CREATE_JOINABLE &&
	    state != PTHREAD_CREATE_DETACHED)
		return EINVAL;
	a->pta_flags = state;
	return 0;
}

#define GETTER(name, type, field)					\
int									\
pthread_attr_get##name(const pthread_attr_t *a, type *p)		\
{									\
									\
	*p = attr_of(a)->field;						\
	return 0;							\
}
#define SETTER(name, type, field, ok)					\
int									\
pthread_attr_set##name(pthread_attr_t *a, type v)			\
{									\
	struct attr *at;						\
									\
	if (!(ok))							\
		return EINVAL;						\
	if ((at = attr_change(a)) == NULL)				\
		return ENOMEM;						\
	at->field = v;							\
	return 0;							\
}

GETTER(stacksize, size_t, stacksize)
SETTER(stacksize, size_t, stacksize, v >= PTHREAD_STACK_MIN)
GETTER(guardsize, size_t, guardsize)
SETTER(guardsize, size_t, guardsize, 1)
GETTER(stackaddr, void *, stack)
SETTER(stackaddr, void *, stack, v != NULL)
GETTER(inheritsched, int, inherit)
SETTER(inheritsched, int, inherit,
    v == PTHREAD_INHERIT_SCHED || v == PTHREAD_EXPLICIT_SCHED)
GETTER(scope, int, scope)
SETTER(scope, int, scope,
    v == PTHREAD_SCOPE_PROCESS || v == PTHREAD_SCOPE_SYSTEM)

int
pthread_attr_getstack(const pthread_attr_t *a, void **stack, size_t *size)
{

	*stack = attr_of(a)->stack;
	*size = attr_of(a)->stacksize;
	return 0;
}

int
pthread_attr_setstack(pthread_attr_t *a, void *stack, size_t size)
{
	int r;

	if ((r = pthread_attr_setstacksize(a, size)) == 0)
		r = pthread_attr_setstackaddr(a, stack);
	return r;
}

/* One policy and one priority: what sched_get_priority_min() says. */
int
pthread_attr_getschedpolicy(const pthread_attr_t *a __unused, int *policy)
{

	*policy = SCHED_OTHER;
	return 0;
}

int
pthread_attr_setschedpolicy(pthread_attr_t *a __unused, int policy)
{

	return policy == SCHED_OTHER ? 0 : ENOTSUP;
}

int
pthread_attr_getschedparam(const pthread_attr_t *a __unused,
	struct sched_param *p)
{

	memset(p, 0, sizeof(*p));
	return 0;
}

int
pthread_attr_setschedparam(pthread_attr_t *a __unused,
	const struct sched_param *p)
{

	return p->sched_priority == 0 ? 0 : ENOTSUP;
}

int
pthread_getschedparam(pthread_t t __unused, int *policy, struct sched_param *p)
{

	*policy = SCHED_OTHER;
	memset(p, 0, sizeof(*p));
	return 0;
}

int
pthread_setschedparam(pthread_t t __unused, int policy,
	const struct sched_param *p)
{

	return policy == SCHED_OTHER && p->sched_priority == 0 ? 0 : ENOTSUP;
}

int
pthread_setschedprio(pthread_t t __unused, int prio)
{

	return prio == 0 ? 0 : ENOTSUP;
}

int
pthread_getconcurrency(void)
{

	return 0;
}

int
pthread_setconcurrency(int n)
{

	return n < 0 ? EINVAL : 0;
}

/* A clock of one thread is not to be had. */
int
pthread_getcpuclockid(pthread_t t __unused, clockid_t *clk __unused)
{

	return ENOENT;
}

/* What a running thread was made with.  Of the first one the stack is not
 * known: the kernel made it, and lets it grow.
 */
int
pthread_getattr_np(pthread_t t, pthread_attr_t *a)
{
	struct attr *at;

	if (t->pt_main)
		return ENOTSUP;
	(void)pthread_attr_init(a);
	if ((at = attr_change(a)) == NULL)
		return ENOMEM;
	a->pta_flags = LOAD(&t->pt_state) == PT_DETACHED ?
	    PTHREAD_CREATE_DETACHED : 0;
	at->stack = t->pt_stack;
	at->stacksize = t->pt_stacksize;
	at->guardsize = t->pt_guardsize;
	return 0;
}

int
pthread_attr_get_np(pthread_t t, pthread_attr_t *a)
{

	(void)pthread_attr_destroy(a);
	return pthread_getattr_np(t, a);
}

int
pthread_attr_setname_np(pthread_attr_t *a, const char *fmt, void *arg)
{
	struct attr *at;

	if ((at = attr_change(a)) == NULL)
		return ENOMEM;
	(void)snprintf(at->name, sizeof(at->name), fmt, arg);
	return 0;
}

int
pthread_attr_getname_np(const pthread_attr_t *a, char *name, size_t len,
	void **arg)
{

	(void)strlcpy(name, attr_of(a)->name, len);
	if (arg != NULL)
		*arg = NULL;
	return 0;
}

int
pthread_setname_np(pthread_t t, const char *fmt, void *arg)
{

	(void)snprintf(t->pt_name, sizeof(t->pt_name), fmt, arg);
	return 0;
}

int
pthread_getname_np(pthread_t t, char *name, size_t len)
{

	(void)strlcpy(name, t->pt_name, len);
	return 0;
}

/*---------------------------------------------------------------------------*
 *	_lwp_park(2), which is a system call elsewhere			     *
 *---------------------------------------------------------------------------*/

/* A thread has a place for one unpark(), and park() takes it or waits for it.
 * Rust's standard library parks its threads with this.
 */
int
_lwp_unpark(lwpid_t lid, const void *hint __unused)
{
	pthread_t t;

	(void)pthread_self();
	pthread__lock(&pthread__listlock);
	if ((t = pthread__find(lid)) != NULL) {
		STORE(&t->pt_park, 1);
		pthread__wake(&t->pt_park, 1);
	}
	pthread__unlock(&pthread__listlock);
	if (t != NULL)
		return 0;
	errno = ESRCH;
	return -1;
}

int
_lwp_park(clockid_t clk, int flags, const struct timespec *ts, lwpid_t lid,
	const void *hint __unused, const void *unparkhint)
{
	pthread_t self = pthread_self();
	struct timespec until;
	int r;

	if (lid != 0)
		(void)_lwp_unpark(lid, unparkhint);
	if (SWAP(&self->pt_park, 0) != 0) {
		errno = EALREADY;
		return -1;
	}
	if (ts != NULL && !(flags & TIMER_ABSTIME)) {
		(void)clock_gettime(clk, &until);
		timespecadd(&until, ts, &until);
		if (until.tv_sec < ts->tv_sec)
			ts = NULL;	/* for ever */
		else
			ts = &until;
	}
	r = pthread__wait(&self->pt_park, 0, clk, ts);
	if (SWAP(&self->pt_park, 0) != 0)
		return 0;
	errno = r != 0 ? r : EINTR;
	return -1;
}

/*---------------------------------------------------------------------------*
 *	for libc							     *
 *---------------------------------------------------------------------------*/

unsigned	pthread__curcpu(void);

unsigned
pthread__curcpu(void)
{

	return 0;
}

/* There is no system call for this, and none is needed: whoever has asked a
 * server something goes to the end of the queue with the answer.
 */
int
sched_yield(void)
{

	(void)_lwp_self();
	return 0;
}

__strong_alias(__libc_thr_sigsetmask,pthread__sigmask)
__strong_alias(pthread_sigmask,pthread__sigmask)
__strong_alias(__libc_thr_keycreate,pthread_key_create)
__strong_alias(__libc_thr_setspecific,pthread_setspecific)
__strong_alias(__libc_thr_getspecific,pthread_getspecific)
__strong_alias(__libc_thr_keydelete,pthread_key_delete)
__strong_alias(__libc_thr_self,pthread_self)
__strong_alias(__libc_thr_yield,sched_yield)
__strong_alias(__libc_thr_create,pthread_create)
__strong_alias(__libc_thr_exit,pthread_exit)
__strong_alias(__libc_thr_setcancelstate,pthread_setcancelstate)
__strong_alias(__libc_thr_equal,pthread_equal)
__strong_alias(__libc_thr_curcpu,pthread__curcpu)
