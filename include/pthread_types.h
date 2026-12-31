/*
 * The types of <pthread.h>.
 *
 * Their sizes and what a static initializer puts in them are those of NetBSD
 * for LP64, because programs know them without having seen this file: Rust's
 * libc crate writes them out by itself.  What the fields in between mean is
 * our own business, see lib/libpthread.  All that is not a magic number starts
 * out as zero.
 */
#ifndef _PTHREAD_TYPES_H_
#define _PTHREAD_TYPES_H_

#include <sys/types.h>

struct __pthread_st;
typedef struct __pthread_st	*pthread_t;
typedef int			pthread_key_t;

typedef struct __pthread_attr_st {
	unsigned	pta_magic;
	int		pta_flags;
	void		*pta_private;
} pthread_attr_t;

typedef struct __pthread_mutex_st {
	unsigned	ptm_magic;
	unsigned char	ptm_type;
	unsigned char	ptm_pad[3];
	volatile int	ptm_state;	/* 0 free, 1 taken, 2 and waited for */
	int		ptm_pad2;
	pthread_t volatile ptm_owner;	/* but for PTHREAD_MUTEX_NORMAL */
	void		*ptm_pad3;
	unsigned	ptm_recursed;
	void		*ptm_spare;
} pthread_mutex_t;

typedef struct __pthread_mutexattr_st {
	unsigned	ptma_magic;
	void		*ptma_private;
} pthread_mutexattr_t;

typedef struct __pthread_cond_st {
	unsigned	ptc_magic;
	unsigned char	ptc_pad[4];
	volatile int	ptc_seq;	/* counts the signals */
	volatile int	ptc_waiters;
	void		*ptc_pad2[2];
	void		*ptc_private;	/* clock */
} pthread_cond_t;

typedef struct __pthread_condattr_st {
	unsigned	ptca_magic;
	void		*ptca_private;
} pthread_condattr_t;

typedef struct __pthread_once_st {
	pthread_mutex_t	pto_mutex;
	volatile int	pto_done;
} pthread_once_t;

typedef struct __pthread_spinlock_st {
	unsigned	pts_magic;
	volatile int	pts_spin;
	int		pts_flags;
} pthread_spinlock_t;

typedef struct __pthread_rwlock_st {
	unsigned	ptr_magic;
	unsigned char	ptr_pad[4];
	volatile int	ptr_lock;	/* of the fields below */
	volatile int	ptr_seq;	/* changes when it gets free */
	int		ptr_nreaders;
	int		ptr_rwaiters;
	int		ptr_wwaiters;
	int		ptr_pad2;
	void		*ptr_pad3[2];
	pthread_t	ptr_owner;	/* who writes */
	void		*ptr_private;
} pthread_rwlock_t;

typedef struct __pthread_rwlockattr_st {
	unsigned	ptra_magic;
	void		*ptra_private;
} pthread_rwlockattr_t;

typedef struct __pthread_barrier_st {
	unsigned	ptb_magic;
	volatile int	ptb_lock;
	volatile int	ptb_seq;
	unsigned	ptb_initcount;
	unsigned	ptb_curcount;
	void		*ptb_private;
} pthread_barrier_t;

typedef struct __pthread_barrierattr_st {
	unsigned	ptba_magic;
	void		*ptba_private;
} pthread_barrierattr_t;

#define	_PT_MUTEX_MAGIC		0x33330003
#define	_PT_COND_MAGIC		0x55550005
#define	_PT_RWLOCK_MAGIC	0x99990009

#endif /* !_PTHREAD_TYPES_H_ */
