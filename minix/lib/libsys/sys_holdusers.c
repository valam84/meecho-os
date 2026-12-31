#include "syslib.h"

#include <string.h>

/*
 * Keep user processes from running for so many clock ticks, or let them go
 * (0). To hold them longer, ask again before the time is over.
 */
int
sys_holdusers(clock_t ticks)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.HOLD_TICKS = (long)ticks;

	return _kernel_call(SYS_HOLDUSERS, &m);
}
