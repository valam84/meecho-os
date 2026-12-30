#include <sys/cdefs.h>
#include <lib.h>
#include "namespace.h"

#include <minix/minlib.h>
#include <string.h>
#include <sys/time.h>

#ifdef __weak_alias
__weak_alias(clock_getres, __clock_getres50);
#endif

int clock_getres(clockid_t clock_id, struct timespec *res)
{
  message m;
  u64_t ns;

  if ((clock_id == CLOCK_MONOTONIC || clock_id == CLOCK_MONOTONIC_RAW) &&
      minix_monotonic_ns(&ns) == 0) {	/* see clock_gettime.c */
	res->tv_sec = 0;
	res->tv_nsec = 1000;
	return 0;
  }

  memset(&m, 0, sizeof(m));
  m.m_lc_pm_time.clk_id = clock_id;

  if (_syscall(PM_PROC_NR, PM_CLOCK_GETRES, &m) < 0)
  	return -1;

  res->tv_sec = m.m_pm_lc_time.sec;
  res->tv_nsec = m.m_pm_lc_time.nsec;

  return 0;
}

