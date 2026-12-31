/* Waiting for a word of memory to change, and waking who waits for it: what
 * mutexes, condition variables and the like are made of.
 *
 * The operations have the numbers and the meaning they have in NetBSD, and in
 * Linux, where they are from.  On MEECHO a futex is private to its process
 * (FUTEX_PRIVATE_FLAG is always implied) and the operations that move waiters
 * to another word are not there; __futex() refuses them with ENOSYS.
 */
#ifndef _SYS_FUTEX_H_
#define _SYS_FUTEX_H_

#include <sys/cdefs.h>
#include <sys/types.h>
#include <sys/time.h>

#define FUTEX_WAIT		0	/* sleep if *uaddr is still val; the
					 * timeout is relative */
#define FUTEX_WAKE		1	/* wake up to val waiters */
#define FUTEX_WAIT_BITSET	9	/* the timeout is a point in time, val3
					 * says which wakes to hear */
#define FUTEX_WAKE_BITSET	10	/* wake only who shares a bit in val3 */

#define FUTEX_PRIVATE_FLAG	0x080
#define FUTEX_CLOCK_REALTIME	0x100	/* of a point in time; without this
					 * flag it is on CLOCK_MONOTONIC */

#define FUTEX_CMD_MASK	(~(FUTEX_PRIVATE_FLAG | FUTEX_CLOCK_REALTIME))

#define FUTEX_BITSET_MATCH_ANY	((int)0xffffffff)

#define FUTEX_WAIT_PRIVATE		(FUTEX_WAIT | FUTEX_PRIVATE_FLAG)
#define FUTEX_WAKE_PRIVATE		(FUTEX_WAKE | FUTEX_PRIVATE_FLAG)
#define FUTEX_WAIT_BITSET_PRIVATE	(FUTEX_WAIT_BITSET | FUTEX_PRIVATE_FLAG)
#define FUTEX_WAKE_BITSET_PRIVATE	(FUTEX_WAKE_BITSET | FUTEX_PRIVATE_FLAG)

__BEGIN_DECLS
int	__futex(volatile int *, int, int, const struct timespec *,
	    volatile int *, int, int);
__END_DECLS

#endif /* _SYS_FUTEX_H_ */
