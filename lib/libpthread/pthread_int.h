/* What the files of libpthread know of each other; see pthread.c. */
#ifndef _PTHREAD_INT_H_
#define _PTHREAD_INT_H_

#define __LIBPTHREAD_SOURCE__

#include <sys/types.h>
#include <sys/futex.h>
#include <sys/queue.h>
#include <sys/tls.h>

#include <errno.h>
#include <lwp.h>
#include <pthread.h>
#include <stdint.h>

struct __pthread_st {
	unsigned	pt_magic;
	lwpid_t		pt_lid;
	volatile int	pt_state;	/* PT_*, a futex */
	int		pt_main;
	void		*(*pt_func)(void *);
	void		*pt_arg;
	void		*pt_retval;

	void		*pt_map;	/* what to unmap with the thread */
	size_t		pt_maplen;
	void		*pt_stack;	/* lowest address, without the guard */
	size_t		pt_stacksize;
	size_t		pt_guardsize;
	struct tls_tcb	*pt_tcb;

	struct _pthread_cleanup *pt_cleanup;
	volatile int	pt_cancelled;	/* asked to end */
	int		pt_canceloff;	/* PTHREAD_CANCEL_DISABLE */
	int		pt_cancelasync;	/* only remembered */
	volatile int *volatile pt_waiton; /* in a wait that a cancel ends */
	int		pt_exiting;
	int		pt_rdlocks;	/* read locks held */
	volatile int	pt_park;	/* 1: an unpark came first */

	void		*pt_tsd[PTHREAD_KEYS_MAX];
	int		pt_tsdused;
	char		pt_name[PTHREAD_MAX_NAMELEN_NP];
	LIST_ENTRY(__pthread_st) pt_list;	/* all threads */
	SLIST_ENTRY(__pthread_st) pt_dead;	/* ended, not waited for */
};

#define PT_MAGIC	0x11110001U

/* States of a thread. */
#define PT_JOINABLE	0
#define PT_DETACHED	1
#define PT_DONE		2

/* A lock for the insides, which needs no thread to own it. */
void	pthread__lock(volatile int *) __dso_hidden;
void	pthread__unlock(volatile int *) __dso_hidden;

/* Wait for *p to be no longer 'val', or for a wake, or until a point in time
 * on the given clock.  Answers 0, ETIMEDOUT, EINTR or EINVAL.
 */
int	pthread__wait(volatile int *, int, clockid_t,
	    const struct timespec *) __dso_hidden;
/* The same, but pthread_cancel() ends it too, as if there had been a wake. */
int	pthread__cwait(volatile int *, int, clockid_t,
	    const struct timespec *) __dso_hidden;
void	pthread__wake(volatile int *, int) __dso_hidden;

pthread_t pthread__find(lwpid_t) __dso_hidden;
extern volatile int pthread__listlock __dso_hidden;

/* May this thread end now, and was it asked to? */
#define PT_CANCELLED(t)	\
	((t)->pt_cancelled && !(t)->pt_canceloff && !(t)->pt_exiting)

#define CAS(p, old, new)	__sync_val_compare_and_swap((p), (old), (new))
#define SWAP(p, val)		__atomic_exchange_n((p), (val), __ATOMIC_SEQ_CST)
#define LOAD(p)			__atomic_load_n((p), __ATOMIC_SEQ_CST)
#define STORE(p, val)		__atomic_store_n((p), (val), __ATOMIC_SEQ_CST)
#define ADD(p, n)		__sync_add_and_fetch((p), (n))

#endif /* !_PTHREAD_INT_H_ */
