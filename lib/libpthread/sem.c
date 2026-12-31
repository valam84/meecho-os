/*
 * POSIX semaphores without a name, for the threads of one process.  The named
 * ones, which processes share, are not there.
 */
#include <sys/cdefs.h>

#include "pthread_int.h"

#include <semaphore.h>
#include <stdlib.h>

struct _sem_st {
	volatile int	count;		/* may be read as unsigned */
	volatile int	waiters;
};

static int
fail(int e)
{

	errno = e;
	return -1;
}

int
sem_init(sem_t *sem, int pshared, unsigned value)
{

	if (pshared)
		return fail(ENOSYS);
	if (value > 0x7fffffff)
		return fail(EINVAL);
	if ((*sem = calloc(1, sizeof(**sem))) == NULL)
		return fail(ENOSPC);
	(*sem)->count = (int)value;
	return 0;
}

int
sem_destroy(sem_t *sem)
{

	/* The last waiter may just be leaving, see pthread_cond_destroy(). */
	while (LOAD(&(*sem)->waiters) != 0)
		(void)sched_yield();
	free(*sem);
	*sem = NULL;
	return 0;
}

int
sem_trywait(sem_t *sem)
{
	int c;

	while ((c = LOAD(&(*sem)->count)) > 0)
		if (CAS(&(*sem)->count, c, c - 1) == c)
			return 0;
	return fail(EAGAIN);
}

int
sem_timedwait(sem_t *sem, const struct timespec *until)
{
	int r = 0;

	pthread_testcancel();
	while (sem_trywait(sem) != 0) {
		if (r == ETIMEDOUT || r == EINVAL || r == EINTR)
			return fail(r);
		(void)ADD(&(*sem)->waiters, 1);
		r = pthread__cwait(&(*sem)->count, 0, CLOCK_REALTIME, until);
		(void)ADD(&(*sem)->waiters, -1);
		pthread_testcancel();
	}
	return 0;
}

int
sem_wait(sem_t *sem)
{

	return sem_timedwait(sem, NULL);
}

/* May be called by a signal handler. */
int
sem_post(sem_t *sem)
{
	int c;

	do {
		if ((c = LOAD(&(*sem)->count)) == 0x7fffffff)
			return fail(EOVERFLOW);
	} while (CAS(&(*sem)->count, c, c + 1) != c);
	if (LOAD(&(*sem)->waiters) != 0)
		pthread__wake(&(*sem)->count, 1);
	return 0;
}

int
sem_getvalue(sem_t *sem, int *value)
{

	*value = LOAD(&(*sem)->count);
	return 0;
}

sem_t *
sem_open(const char *name __unused, int flags __unused, ...)
{

	errno = ENOSYS;
	return SEM_FAILED;
}

int
sem_close(sem_t *sem __unused)
{

	return fail(EINVAL);
}

int
sem_unlink(const char *name __unused)
{

	return fail(ENOSYS);
}
