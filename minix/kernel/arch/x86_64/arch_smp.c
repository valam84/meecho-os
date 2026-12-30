/*
 * Bringing the other CPUs up, and talking to them once they are.
 *
 * ACPI lists the CPUs by the number of their local APIC.  Each is started by
 * two messages to that APIC: INIT, which resets it, and STARTUP, which names a
 * page below 1 MB to begin at in real mode.  From there head.S takes it to
 * long mode and to smp_ap_boot() on its own kernel stack.
 *
 * What is shared and what is not follows the aarch64 port, for the reasons
 * given there: devices interrupt the first CPU only, the kernel runs under
 * one lock, taken and let go in context_stop().
 */

#include "kernel/kernel.h"
#include "kernel/clock.h"
#include "kernel/interrupt.h"
#include "kernel/proc.h"
#include "kernel/smp.h"

#include <assert.h>
#include <string.h>

#include <machine/interrupt.h>
#include <machine/vm.h>

#include "arch_proto.h"

/* The local APIC of each CPU; the first is the one that booted. */
static u32_t cpu_apic_id[CONFIG_MAX_CPUS];

/* Where the others begin: a page below 1 MB. */
static phys_bytes ap_page;

/* The number the next CPU to arrive takes, or -1; see head.S. */
volatile int ap_claim = -1;

static volatile int ap_cpu_ready = -1;
static volatile u64_t ap_tsc;

/* The CPU that is stopping the others, or -1, and which of them have. */
static volatile int halt_requester = -1;
static volatile int cpu_down[CONFIG_MAX_CPUS];

/*===========================================================================*
 *				the lock				     *
 *===========================================================================*/
static inline int
try_lock(atomic_t *lock)
{
	atomic_t v = 1;

	__asm__ volatile("xchgl %0, %1" : "+r"(v), "+m"(*lock) :: "memory");
	return v == 0;
}

/* Zero when the lock is taken, nonzero if the counter got there first. */
int
arch_spinlock_lock_until(atomic_t *lock, u64_t deadline)
{
	while (!try_lock(lock))
		/* Watching costs the bus nothing; trying does. */
		while (*(volatile atomic_t *)lock != 0) {
			if (rdtsc_ordered() >= deadline)
				return 1;
			arch_pause();
		}
	return 0;
}

void
arch_spinlock_lock(atomic_t *lock)
{
	(void)arch_spinlock_lock_until(lock, ~(u64_t)0);
}

void
arch_spinlock_unlock(atomic_t *lock)
{
	/* Stores are not reordered here, so a plain one releases. */
	__insn_barrier();
	*(volatile atomic_t *)lock = 0;
}

u64_t
lockwd_arch_freq(void)
{
	return tsc_freq();
}

void
lockwd_arch_init(u64_t freq)
{
	/* The wait above looks at the counter by itself. */
}

/*===========================================================================*
 *				ap_low_ram				     *
 *===========================================================================*/
/*
 * A range of RAM the loader reports.  Nobody else uses what is below 1 MB
 * (add_ram()), firmware possibly excepted: it keeps its things at the two
 * ends, so this stays clear of them, and what was in the page is put back.
 */
void
ap_low_ram(phys_bytes from, phys_bytes to)
{
	from = MAX(pg_roundup(from), 0x10000);
	to = MIN(to, 0x90000);
	if (ap_page == 0 && from + AMD64_PAGE_SIZE <= to)
		ap_page = from;
}

/*===========================================================================*
 *				discover_cpus				     *
 *===========================================================================*/
static unsigned
discover_cpus(void)
{
	u32_t me;
	unsigned i, n = 1;

	if (!lapic_usable())
		return 1;

	cpu_apic_id[0] = me = lapic_id();
	for (i = 0; i < acpi_ncpus; i++) {
		if (acpi_cpus[i] == me)
			continue;
		if (n == CONFIG_MAX_CPUS) {
			printf("SMP: more than %d CPUs, ignoring the rest\n",
			    CONFIG_MAX_CPUS);
			break;
		}
		cpu_apic_id[n++] = acpi_cpus[i];
	}
	if (n > 1 && ap_page == 0) {
		printf("SMP: no memory below 1 MB to start CPUs in\n");
		return 1;
	}
	return n;
}

static void
delay_us(unsigned us)
{
	u64_t until = rdtsc_ordered() + tsc_freq() / 1000000 * us;

	while (rdtsc_ordered() < until)
		arch_pause();
}

/*
 * Programs read the time from the counter of the CPU they are on, so the
 * counters have to agree.  They do on any PC of the last fifteen years, unless
 * the firmware has meddled; this only notices a difference of milliseconds.
 */
static void
check_tsc(unsigned cpu, u64_t from)
{
	u64_t it = ap_tsc, to = rdtsc_ordered();

	if (it < from || it > to)
		printf("SMP: the clock of CPU %u is %s by about %u ms\n", cpu,
		    it < from ? "behind" : "ahead", (unsigned)
		    ((it < from ? from - it : it - to) / (tsc_freq() / 1000)));
}

/*===========================================================================*
 *				start_ap				     *
 *===========================================================================*/
/* Nonzero when the CPU has reported from C. */
static int
start_ap(unsigned cpu)
{
	u32_t id = cpu_apic_id[cpu];
	u64_t from = rdtsc_ordered();
	int i, try;

	ap_claim = (int)cpu;

	lapic_ipi(id, ICR_INIT);
	delay_us(10 * 1000);

	/* The second one is for a CPU that missed the first, and does nothing
	 * to one that did not. */
	for (try = 0; try < 2; try++) {
		lapic_ipi(id, ICR_STARTUP | (u32_t)(ap_page >> 12));
		for (i = 0; i < (try == 0 ? 10 : 2000); i++) {
			if (ap_cpu_ready == (int)cpu) {
				check_tsc(cpu, from);
				return 1;
			}
			delay_us(100);
		}
	}

	/* Take the number back, unless it has just gone. */
	i = -1;
	__asm__ volatile("xchgl %0, %1" : "+r"(i), "+m"(ap_claim) :: "memory");
	if (i == -1) {
		delay_us(100 * 1000);
		return ap_cpu_ready == (int)cpu;
	}
	return 0;
}

/*===========================================================================*
 *				smp_init				     *
 *===========================================================================*/
void
smp_init(void)
{
	static char saved[256];
	size_t len = ap_start16_end - ap_start16;
	unsigned cpu, n, found;
	void *page;

	bsp_cpu_id = 0;
	cpu_set_flag(0, CPU_IS_BSP);

	ncpus = 1;
	if ((n = found = discover_cpus()) == 1)
		return;			/* main.c goes on with one */

	lapic_timer_calibrate();
	page = (void *)phys2vir(ap_page);
	assert(len <= sizeof(saved));
	memcpy(saved, page, len);
	memcpy(page, ap_start16, len);

	/*
	 * The numbers have to have no gaps, so a CPU that does not come up
	 * leaves its own to the next.
	 */
	for (cpu = 1; cpu < n; ) {
		if (start_ap(cpu)) {
			cpu_set_flag(cpu, CPU_IS_READY);
			cpu++;
			continue;
		}
		printf("SMP: the CPU with APIC id %u did not come up\n",
		    cpu_apic_id[cpu]);
		n--;
		memmove(&cpu_apic_id[cpu], &cpu_apic_id[cpu + 1],
		    (n - cpu) * sizeof(cpu_apic_id[0]));
	}
	/* One that did not come up in time may still try. */
	if (n == found)
		memcpy(page, saved, len);

	ncpus = n;
	printf("SMP: %u CPUs\n", ncpus);

	bsp_finish_booting();
	NOT_REACHABLE;
}

/*===========================================================================*
 *				smp_ap_boot				     *
 *===========================================================================*/
void
smp_ap_boot(unsigned cpu)
{
	prot_cpu_init(cpu);		/* from here on cpuid works */
	pg_ap_load();
	lapic_ap_init();
	cpu_apic_id[cpu] = lapic_id();	/* it may be one given up on before */

	/* Before any lock: the first CPU waits for this with the big one. */
	ap_tsc = rdtsc_ordered();
	barrier();
	ap_cpu_ready = (int)cpu;

	spinlock_lock(&boot_lock);
	BKL_LOCK();
	smp_halt_if_stopping();

	arch_init();
	fpu_init();
	cpu_identify();
	cycles_accounting_init();

	if (app_cpu_init_timer(system_hz))
		panic("CPU %u has no clock source", cpu);

	get_cpulocal_var(proc_ptr) = get_cpulocal_var_ptr(idle_proc);
	get_cpulocal_var(bill_ptr) = get_cpulocal_var_ptr(idle_proc);

	ap_boot_finished(cpu);
	spinlock_unlock(&boot_lock);

	switch_to_user();
	NOT_REACHABLE;
}

void
arch_send_smp_schedule_ipi(unsigned cpu)
{
	lapic_ipi(cpu_apic_id[cpu], ICR_FIXED | IPI_SCHED_VECTOR);
}

/*===========================================================================*
 *				stopping				     *
 *===========================================================================*/
void
arch_smp_halt_cpu(void)
{
	cpu_down[cpuid] = 1;
	barrier();

	/* A halted CPU with the lock would stop the machine, not itself. */
	BKL_UNLOCK();

	for (;;)
		__asm__ volatile("cli; hlt");
}

void
smp_halt_if_stopping(void)
{
	int requester = halt_requester;

	if (requester < 0 || requester == (int)cpuid)
		return;

	stop_local_timer();
	arch_smp_halt_cpu();
}

void
smp_shutdown_aps(void)
{
	unsigned cpu, me = cpuid;
	int i;

	if (ncpus == 1)
		return;

	/* Whoever gets the lock from here on stops instead of working. */
	for (cpu = 0; cpu < ncpus; cpu++)
		cpu_down[cpu] = 0;
	halt_requester = (int)me;
	barrier();

	BKL_UNLOCK();

	for (cpu = 0; cpu < ncpus; cpu++) {
		if (cpu == me || !cpu_test_flag(cpu, CPU_IS_READY))
			continue;

		lapic_ipi(cpu_apic_id[cpu], ICR_FIXED | IPI_HALT_VECTOR);

		/* Not forever: one that hangs must not take the shutdown
		 * along. */
		for (i = 0; i < 2000 && !cpu_down[cpu]; i++)
			delay_us(100);
		if (!cpu_down[cpu])
			printf("SMP: CPU %u did not stop\n", cpu);
	}

	BKL_LOCK();
	ncpus = 1;
}
