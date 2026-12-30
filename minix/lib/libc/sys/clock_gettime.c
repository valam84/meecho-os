#include <sys/cdefs.h>
#include <lib.h>
#include "namespace.h"

#include <minix/minlib.h>
#include <string.h>
#include <sys/time.h>

#ifdef __weak_alias
__weak_alias(clock_gettime, __clock_gettime50);
#endif

int clock_gettime(clockid_t clock_id, struct timespec *res)
{
  message m;
  u64_t ns;

  /*
   * PM counts clock ticks, ten milliseconds each: enough for the date, not
   * for a frame of a screen.  And this is a few instructions, not a message.
   */
  if ((clock_id == CLOCK_MONOTONIC || clock_id == CLOCK_MONOTONIC_RAW) &&
      minix_monotonic_ns(&ns) == 0) {
	res->tv_sec = ns / 1000000000;
	res->tv_nsec = ns % 1000000000;
	return 0;
  }

  memset(&m, 0, sizeof(m));
  m.m_lc_pm_time.clk_id = clock_id;

  if (_syscall(PM_PROC_NR, PM_CLOCK_GETTIME, &m) < 0)
  	return -1;

  res->tv_sec = m.m_pm_lc_time.sec;
  res->tv_nsec = m.m_pm_lc_time.nsec;

  return 0;
}

