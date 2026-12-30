#ifndef _X86_64_SMP_H_
#define _X86_64_SMP_H_

/* What the generic SMP code needs from this architecture. */

#ifndef __ASSEMBLY__

#include <minix/type.h>

#include "archconst.h"
#include "cpufunc.h"		/* barrier() */

/*
 * Out of struct cpu_area, which GS holds from the first instruction in C on.
 * Not const: a CPU's number does not change, but the function a compiler
 * inlines this into may be the one that sets GS.
 */
static inline unsigned
arch_cpuid(void)
{
	u32_t id;

	__asm__ volatile("movl %%gs:%c1, %0" : "=r"(id) : "i"(CPU_CPU));

	return id;
}

#define cpuid		arch_cpuid()

/* Nothing has been started yet, so there is nothing to undo. */
#define smp_single_cpu_fallback() do {		\
	bsp_cpu_id = 0;				\
	ncpus = 1;				\
	bsp_finish_booting();			\
} while (0)

/* Where head.S sends a CPU, in the upper half and on its own stack. */
__dead void smp_ap_boot(unsigned cpu);

/* Stop here if another CPU is shutting the machine down; for whoever has just
 * taken the big kernel lock. */
void smp_halt_if_stopping(void);

/* The lock watchdog, kernel/lockwd.c. */
struct proc;
void lockwd_cpu_init(void);
void bkl_lock_watched(struct proc *p);
void bkl_unlock_watched(void);
void stop_local_timer_idle(void);
#define stop_local_timer_idle stop_local_timer_idle

#endif /* __ASSEMBLY__ */

#endif /* _X86_64_SMP_H_ */
