#ifndef _MINIX_FUTEX_H
#define _MINIX_FUTEX_H

/*
 * The kernel's half of futex(2): SYS_FUTEX, the kernel call every process may
 * make.  Programs use __futex() (<sys/futex.h>) or _lwp_park() and never see
 * these.
 *
 * Threads meet on a word of the memory they share.  The word belongs to one
 * process: a page shared with another one (memfd, shmat) is there under an
 * address of its own, and a wake in one process is not heard in the other.
 */
#define FUTEX_KOP_WAIT	1	/* sleep, if the word still holds val */
#define FUTEX_KOP_WAKE	2	/* wake up to val of who sleeps on it */

#define FUTEX_FOREVER	(~(uint64_t)0)	/* timeout: none */

#endif /* _MINIX_FUTEX_H */
