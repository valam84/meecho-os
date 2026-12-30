/* The kernel call implemented in this file:
 *   m_type:	SYS_FUTEX
 *
 * The parameters for this kernel call are:
 *   m_lc_krn_futex.op		FUTEX_KOP_WAIT or FUTEX_KOP_WAKE
 *   m_lc_krn_futex.addr	the word, 32 bits, aligned
 *   m_lc_krn_futex.val		what it is expected to hold; how many to wake
 *   m_lc_krn_futex.bitset	which wakes this sleep is for; who to wake
 *   m_lc_krn_futex.timeout	nanoseconds, or FUTEX_FOREVER
 *
 * The result is OK, EAGAIN (the word had changed already), ETIMEDOUT or EINTR
 * for a wait, and the number of threads woken for a wake.
 *
 * This is what threads block on, and the only kernel call a user process may
 * make.  It is here and not in a server because it is the slow path of every
 * lock: one trip into the kernel, instead of a message each way and two
 * switches of address space.  And it is little enough to be here: the kernel
 * reads one word of the caller's own memory and keeps no state but in the
 * slots of those who sleep.
 *
 * Nobody can slip in between the look at the word and the sleep, because both
 * happen in one kernel call and a wake is another.
 */

#include "kernel/system.h"
#include "kernel/vm.h"
#include "kernel/clock.h"

#include <assert.h>
#include <minix/endpoint.h>
#include <minix/futex.h>
#include <string.h>

/*===========================================================================*
 *				futex_unlink				     *
 *===========================================================================*/
static void
futex_unlink(struct proc *p)
{
  struct proc **pp;

  for (pp = &proc_owner(p)->p_futex.sleepers; *pp != p;
      pp = &(*pp)->p_futex.next)
	assert(*pp != NULL);
  *pp = p->p_futex.next;
  p->p_futex.next = NULL;

  reset_kernel_timer(&p->p_futex.timer);
}

/*===========================================================================*
 *				futex_cancel				     *
 *===========================================================================*/
void
futex_cancel(struct proc *p, int result)
{
/* End p's sleep, if it is asleep, with the given result.  The reply to its
 * kernel call goes out the way a message does, on its way back to user mode:
 * its address space need not be the current one here.
 */
  if (!RTS_ISSET(p, RTS_FUTEX))
	return;

  futex_unlink(p);

  assert(!(p->p_misc_flags & MF_DELIVERMSG));
  memset(&p->p_delivermsg, 0, sizeof(p->p_delivermsg));
  p->p_delivermsg.m_source = SYSTEM;
  p->p_delivermsg.m_type = result;
  p->p_misc_flags |= MF_DELIVERMSG;

  RTS_UNSET(p, RTS_FUTEX);
}

#if USE_FUTEX

/*===========================================================================*
 *				futex_timeout				     *
 *===========================================================================*/
static void
futex_timeout(int ep)
{
  int nr;

  if (isokendpt(ep, &nr))
	futex_cancel(proc_addr(nr), ETIMEDOUT);
}

/*===========================================================================*
 *				do_futex				     *
 *===========================================================================*/
int
do_futex(struct proc *caller, message *m_ptr)
{
  struct proc *owner = proc_owner(caller), *p, *next, **pp;
  vir_bytes addr = m_ptr->m_lc_krn_futex.addr;
  u32_t bitset = m_ptr->m_lc_krn_futex.bitset;
  u32_t val = m_ptr->m_lc_krn_futex.val;
  u64_t timeout = m_ptr->m_lc_krn_futex.timeout;
  u64_t ticks;
  u32_t word;
  int r, woken;

  if ((addr & (sizeof(word) - 1)) != 0 || bitset == 0)
	return EINVAL;

  switch (m_ptr->m_lc_krn_futex.op) {
  case FUTEX_KOP_WAIT:
	/* May end in VMSUSPEND, and then all of this is done again. */
	r = data_copy_vmcheck(caller, caller->p_endpoint, addr, KERNEL,
	    (vir_bytes)&word, sizeof(word));
	if (r != OK)
		return r;
	if (word != val)
		return EAGAIN;
	if (timeout == 0)
		return ETIMEDOUT;

	caller->p_futex.addr = addr;
	caller->p_futex.bitset = bitset;
	caller->p_futex.next = NULL;
	for (pp = &owner->p_futex.sleepers; *pp != NULL;
	    pp = &(*pp)->p_futex.next)
		;
	*pp = caller;

	/* At least as long as asked: the tick under way does not count. */
	if (timeout != FUTEX_FOREVER) {
		ticks = timeout / (1000000000 / system_hz) + 2;
		if (ticks > TMRDIFF_MAX)
			ticks = TMRDIFF_MAX;
		set_kernel_timer(&caller->p_futex.timer,
		    get_monotonic() + (clock_t)ticks, futex_timeout,
		    caller->p_endpoint);
	}

	RTS_SET(caller, RTS_FUTEX);
	return EDONTREPLY;

  case FUTEX_KOP_WAKE:
	woken = 0;
	for (p = owner->p_futex.sleepers; p != NULL && (u32_t)woken < val;
	    p = next) {
		next = p->p_futex.next;
		if (p->p_futex.addr != addr || !(p->p_futex.bitset & bitset))
			continue;
		futex_cancel(p, OK);
		woken++;
	}
	return woken;
  }

  return EINVAL;
}

#endif /* USE_FUTEX */
