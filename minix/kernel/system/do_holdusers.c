/* The kernel call implemented in this file:
 *   m_type:	SYS_HOLDUSERS
 *
 * The parameters for this kernel call are:
 *   HOLD_TICKS		for how long; 0: let them go
 *
 * A laptop whose lid is shut stands still: no user process gets a CPU, while
 * the drivers and servers go on answering their hardware and each other.
 * Nothing is done to the processes themselves - they stay runnable, stopped
 * jobs stay stopped, nobody gets a signal - the scheduler only passes them
 * over (pick_proc()).  A processor with nothing else to do then halts.
 *
 * The hold is a lease.  Whoever asked for it has to ask again before it runs
 * out, so that a driver which dies or hangs in its sleep gives the machine
 * back instead of taking it along.
 */

#include "kernel/system.h"
#include "kernel/clock.h"

#define HOLD_MAX_SECONDS	60

int do_holdusers(struct proc * caller, message * m_ptr)
{
  long ticks = m_ptr->HOLD_TICKS;

  if (ticks < 0 || ticks > HOLD_MAX_SECONDS * (long)system_hz)
	return EINVAL;

  hold_users(ticks == 0 ? 0 : get_monotonic() + ticks);
  return OK;
}
