/*
 * Whether the machine is on its way off already.  Somebody who chooses "power
 * off" and shuts the lid means just that: were the programs stopped then,
 * shutdown(8) among them, the machine would lie in a bag, hot and awake.
 */
#include <minix/drivers.h>
#include <minix/syslib.h>
#include <stdlib.h>
#include <string.h>

#include <machine/archtypes.h>
#include "kernel/proc.h"
#include "service.h"

int
going_down(void)
{
	static const char *const names[] = { "shutdown", "reboot", "poweroff",
	    "halt" };
	struct proc *tab;
	unsigned i, k;
	int found = 0;

	if ((tab = calloc(NR_TASKS + NR_PROCS, sizeof(*tab))) == NULL)
		return 0;
	if (sys_getproctab(tab) == OK)
		for (i = NR_TASKS; i < NR_TASKS + NR_PROCS; i++)
			for (k = 0; k < __arraycount(names); k++)
				if (!isemptyp(&tab[i]) &&
				    !strcmp(tab[i].p_name, names[k]))
					found = 1;
	free(tab);
	return found;
}
