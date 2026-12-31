/* __futex(2): a kernel call, the only one a user process may make.  See
 * <sys/futex.h>, and do_futex() in the kernel.
 */
#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <minix/futex.h>
#include <sys/futex.h>
#include <string.h>
#include <time.h>

/*
 * The time from now until a deadline, or the length of a timeout, in
 * nanoseconds.  One too long to count is no timeout at all.
 */
static uint64_t
nsec_left(const struct timespec *ts, const struct timespec *now)
{
	int64_t sec = ts->tv_sec, nsec = ts->tv_nsec;

	if (now != NULL) {
		if (sec < now->tv_sec)
			return 0;
		sec -= now->tv_sec;
		nsec -= now->tv_nsec;
		if (nsec < 0) {
			sec--;
			nsec += 1000000000;
		}
		if (sec < 0)
			return 0;
	}
	if (sec > INT64_MAX / 1000000000 - 1)
		return FUTEX_FOREVER;
	return (uint64_t)sec * 1000000000 + nsec;
}

int
__futex(volatile int *uaddr, int op, int val, const struct timespec *timeout,
	volatile int *uaddr2 __unused, int val2 __unused, int val3)
{
	struct timespec now;
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_type = SYS_FUTEX;
	m.m_lc_krn_futex.addr = (vir_bytes)uaddr;
	m.m_lc_krn_futex.val = (uint32_t)val;
	m.m_lc_krn_futex.bitset = (uint32_t)FUTEX_BITSET_MATCH_ANY;
	m.m_lc_krn_futex.timeout = FUTEX_FOREVER;

	switch (op & FUTEX_CMD_MASK) {
	case FUTEX_WAIT_BITSET:
		m.m_lc_krn_futex.bitset = (uint32_t)val3;
		/* FALLTHROUGH */
	case FUTEX_WAIT:
		m.m_lc_krn_futex.op = FUTEX_KOP_WAIT;
		if (timeout == NULL)
			break;
		if (timeout->tv_sec < 0 || timeout->tv_nsec < 0 ||
		    timeout->tv_nsec >= 1000000000) {
			errno = EINVAL;
			return -1;
		}
		if ((op & FUTEX_CMD_MASK) == FUTEX_WAIT) {
			m.m_lc_krn_futex.timeout = nsec_left(timeout, NULL);
			break;
		}
		if (clock_gettime((op & FUTEX_CLOCK_REALTIME) ?
		    CLOCK_REALTIME : CLOCK_MONOTONIC, &now) != 0)
			return -1;
		m.m_lc_krn_futex.timeout = nsec_left(timeout, &now);
		break;
	case FUTEX_WAKE_BITSET:
		m.m_lc_krn_futex.bitset = (uint32_t)val3;
		/* FALLTHROUGH */
	case FUTEX_WAKE:
		if (val < 0) {
			errno = EINVAL;
			return -1;
		}
		m.m_lc_krn_futex.op = FUTEX_KOP_WAKE;
		break;
	default:
		errno = ENOSYS;
		return -1;
	}

	(void)do_kernel_call(&m);	/* what it returns means nothing */
	if ((r = m.m_type) < 0) {
		errno = -r;
		return -1;
	}
	return r;
}
