/*
 * Time: the processor's cycle counter, which measures, and the interval
 * timer of the original PC, which interrupts.
 *
 * The TSC runs at a constant rate on every 64-bit processor worth the name,
 * but that rate is written down nowhere that can be relied on, so it is
 * measured once against the interval timer, whose rate is a constant of the
 * architecture.  The interval timer interrupts the first CPU; the others have
 * their local APIC's.
 *
 * The accounting is the aarch64 port's.
 */

#include "kernel/kernel.h"
#include "kernel/proc.h"
#include "kernel/clock.h"
#include "kernel/interrupt.h"
#include "kernel/glo.h"

#include <assert.h>
#include <minix/u64.h>

#include <sys/sched.h>		/* CP_*, CPUSTATES */
#if CPUSTATES != MINIX_CPUSTATES
/* If this breaks, the accounting below has to be adapted accordingly. */
#error "MINIX_CPUSTATES value is out of sync with NetBSD's!"
#endif

#include <machine/interrupt.h>
#include <machine/vm.h>

#include "archconst.h"
#include "arch_proto.h"
#include "kernel/ktrace.h"

/* The 8253 interval timer, and the port that gates its channel 2. */
#define PIT_HZ		1193182UL
#define PIT_CH0		0x40
#define PIT_CH2		0x42
#define PIT_MODE	0x43
#define PIT_CH0_SQUARE	0x36		/* channel 0, lo/hi byte, mode 3 */
#define PIT_CH2_ONESHOT	0xb0		/* channel 2, lo/hi byte, mode 0 */
#define PORT_B		0x61
#define PORT_B_GATE2	0x01
#define PORT_B_SPEAKER	0x02
#define PORT_B_OUT2	0x20

#define CALIBRATE_HZ	20		/* a twentieth of a second */

static u64_t tsc_hz;
static unsigned tsc_per_ms[CONFIG_MAX_CPUS];
static unsigned tsc_per_tick[CONFIG_MAX_CPUS];
static uint64_t tsc_per_state[CONFIG_MAX_CPUS][CPUSTATES];

static irq_hook_t clock_hook;

void
read_tsc_64(u64_t *t)
{
	*t = rdtsc_ordered();
}

void
read_tsc(u32_t *hi, u32_t *lo)
{
	u64_t t = rdtsc_ordered();

	*hi = (u32_t)(t >> 32);
	*lo = (u32_t)t;
}

/*===========================================================================*
 *				measure_tsc				     *
 *===========================================================================*/
/*
 * Count cycles while channel 2 counts down once.  Polled, so no interrupt is
 * needed, and with a limit, because a machine whose firmware keeps the timer
 * to itself would otherwise stop here without a word.
 */
static u64_t
measure_tsc(void)
{
	unsigned count = PIT_HZ / CALIBRATE_HZ;
	u32_t b;
	u64_t from, to;
	unsigned long spins = 0;

	b = inb(PORT_B) & ~(PORT_B_SPEAKER | PORT_B_GATE2);
	outb(PORT_B, b);
	outb(PIT_MODE, PIT_CH2_ONESHOT);
	outb(PIT_CH2, count & 0xff);
	outb(PIT_CH2, count >> 8);

	from = rdtsc_ordered();
	outb(PORT_B, b | PORT_B_GATE2);
	while (!(inb(PORT_B) & PORT_B_OUT2))
		if (++spins > 10 * 1000 * 1000UL)
			return 0;
	to = rdtsc_ordered();
	outb(PORT_B, b);

	return (to - from) * CALIBRATE_HZ;
}

u64_t
tsc_freq(void)
{
	if (tsc_hz == 0 && (tsc_hz = measure_tsc()) == 0)
		panic("the interval timer does not count: no way to tell how "
		    "fast this processor runs");
	return tsc_hz;
}

#ifdef CONFIG_SMP
/* Whether the tick of each CPU but the first is on. */
static int ap_ticking[CONFIG_MAX_CPUS];

static irq_handler_t tick_handler;

/*
 * Ticks come at fixed moments, whenever the timer was last stopped.  Started
 * afresh at each end of idling, the period would never run out under a process
 * that waits now and then for a server on another CPU, and then its virtual
 * timers, which the tick counts down, stand still.  Every CPU has moments of
 * its own, so as not to meet the others at the kernel lock.
 */
static u64_t ap_next_tick[CONFIG_MAX_CPUS];

static void
ap_timer_start(void)
{
	unsigned cpu = cpuid;
	u64_t *next = &ap_next_tick[cpu], now = rdtsc_ordered();
	u64_t period = tsc_per_tick[cpu];

	if (*next == 0)
		*next = period / CONFIG_MAX_CPUS * cpu;
	if (*next <= now)
		*next += ((now - *next) / period + 1) * period;
	lapic_timer_once(*next - now);
}

int
ap_timer_int_handler(void)
{
	if (ap_ticking[cpuid]) {
		/* Done with, even if it came a little early. */
		ap_next_tick[cpuid] += tsc_per_tick[cpuid];
		ap_timer_start();
	}
	return tick_handler(&clock_hook);
}

void
lockwd_arch_idle_wake(u64_t ticks)
{
	ap_ticking[cpuid] = 0;
	lapic_timer_once(ticks);
}
#endif

int
init_local_timer(unsigned freq)
{
	unsigned count = (PIT_HZ + freq / 2) / freq;

#ifdef CONFIG_SMP
	if (!cpu_is_bsp(cpuid)) {
		restart_local_timer();
		return 0;
	}
#endif

	if (count < 2 || count > 0xffff)
		panic("the interval timer cannot tick at %u Hz", freq);

	outb(PIT_MODE, PIT_CH0_SQUARE);
	outb(PIT_CH0, count & 0xff);
	outb(PIT_CH0, count >> 8);

	return 0;
}

void
stop_local_timer(void)
{
#ifdef CONFIG_SMP
	if (!cpu_is_bsp(cpuid)) {
		ap_ticking[cpuid] = 0;
		lapic_timer_stop();
		return;
	}
#endif
	outb(PIT_MODE, PIT_CH0_SQUARE);		/* no count: it waits */
}

void
restart_local_timer(void)
{
	/* The boot CPU's timer is never stopped while idle. */
#ifdef CONFIG_SMP
	unsigned cpu = cpuid;

	if (!cpu_is_bsp(cpu) && !ap_ticking[cpu]) {
		ap_ticking[cpu] = 1;
		ap_timer_start();
	}
#endif
}

int
register_local_timer_handler(const irq_handler_t handler)
{
#ifdef CONFIG_SMP
	tick_handler = handler;
	if (!cpu_is_bsp(cpuid))
		return 0;
#endif
	put_irq_handler(&clock_hook, CLOCK_IRQ, handler);

	return 0;
}

void
arch_timer_int_handler(void)
{
}

/*===========================================================================*
 *			     cycles_accounting_init			     *
 *===========================================================================*/
void
cycles_accounting_init(void)
{
	unsigned cpu = cpuid;

	(void)tsc_freq();

	tsc_per_ms[cpu] = (unsigned)(tsc_hz / 1000);
	tsc_per_tick[cpu] = (unsigned)(tsc_hz / system_hz);

	cpu_set_freq(cpu, tsc_hz);
	cpu_info[cpu].freq = (u32_t)(tsc_hz / 1000000);

	read_tsc_64(get_cpu_var_ptr(cpu, tsc_ctr_switch));

	/* The clock of programs, minix_monotonic_ns(): from the first CPU. */
	if (kuserinfo.kui_frc_hz == 0) {
		read_tsc_64(&kuserinfo.kui_frc_base);
		kuserinfo.kui_frc_hz = tsc_hz;
	}

	get_cpu_var(cpu, cpu_last_tsc) = 0;
	get_cpu_var(cpu, cpu_last_idle) = 0;
}

/* Wait without the help of an interrupt. */
void
busy_delay_ms(int ms)
{
	u64_t until = rdtsc_ordered() + ms_2_cpu_time(ms);

	while (rdtsc_ordered() < until)
		arch_pause();
}

/*===========================================================================*
 *				ms_2_cpu_time				     *
 *===========================================================================*/
u64_t
ms_2_cpu_time(unsigned ms)
{
	return (u64_t)tsc_per_ms[cpuid] * ms;
}

/*===========================================================================*
 *				cpu_time_2_ms				     *
 *===========================================================================*/
unsigned
cpu_time_2_ms(u64_t cpu_time)
{
	return (unsigned)(cpu_time / tsc_per_ms[cpuid]);
}

/*===========================================================================*
 *				get_cpu_ticks				     *
 *===========================================================================*/
void
get_cpu_ticks(unsigned int cpu, uint64_t ticks[CPUSTATES])
{
	int i;

	/* TODO: make this inter-CPU safe! */
	for (i = 0; i < CPUSTATES; i++) {
		ticks[i] = tsc_per_tick[cpu] ?
		    tsc_per_state[cpu][i] / tsc_per_tick[cpu] : 0;
	}
}

/*===========================================================================*
 *				context_stop				     *
 *===========================================================================*/
void
context_stop(struct proc *p)
{
	/*
	 * Charge everything since the last switch to p, and start a new
	 * interval. Called on every crossing between a process and the
	 * kernel, so this is the single place that says where the machine's
	 * time went.
	 */
	u64_t tsc, tsc_delta;
	u64_t *__tsc_ctr_switch = get_cpulocal_var_ptr(tsc_ctr_switch);
	unsigned int cpu, tpt, counter;

#ifdef CONFIG_SMP
	int must_bkl_unlock = 0;

	cpu = cpuid;

	/*
	 * This runs on every crossing between the kernel and a process and on
	 * no other occasion, which makes it the one place where the big
	 * kernel lock can be taken and released without threading it through
	 * the entry and exit paths in assembly. Ending the account for KERNEL
	 * means the kernel is being left, so the lock goes; ending it for
	 * anything else means the kernel is being entered, so it is taken.
	 */
	if (p == proc_addr(KERNEL)) {
		u64_t tmp;

		read_tsc_64(&tsc);
		tmp = tsc - *__tsc_ctr_switch;
		kernel_ticks[cpu] = kernel_ticks[cpu] + tmp;
		p->p_cycles = p->p_cycles + tmp;
		must_bkl_unlock = 1;
	} else {
		u64_t bkl_tsc;
		atomic_t succ;

		read_tsc_64(&bkl_tsc);
		/* Only an estimate: it may be taken between here and there. */
		succ = big_kernel_lock.val;

		/* With a time limit: see lockwd.c. */
		bkl_lock_watched(p);

		/*
		 * Every way into the kernel passes here, so this is where a
		 * core finds out that another one is stopping the machine -
		 * before it runs the system call or handler it came in for.
		 */
		smp_halt_if_stopping();

		read_tsc_64(&tsc);

		bkl_ticks[cpu] = bkl_ticks[cpu] + tsc - bkl_tsc;
		bkl_tries[cpu]++;
		bkl_succ[cpu] += !(!(succ == 0));

		p->p_cycles = p->p_cycles + tsc - *__tsc_ctr_switch;

		/*
		 * A scheduling IPI may have arrived while this core was
		 * waiting for the lock, and the core that sent it may in turn
		 * be waiting on one of ours. Handling it here, before doing
		 * anything else, is what keeps two cores from waiting on each
		 * other forever.
		 */
		smp_sched_handler();
	}
#else
	read_tsc_64(&tsc);
	p->p_cycles = p->p_cycles + tsc - *__tsc_ctr_switch;
	cpu = 0;
#endif

	tsc_delta = tsc - *__tsc_ctr_switch;

	/*
	 * Ending the account for KERNEL means the kernel is being left, so
	 * this interval is everything the way in cost - entry, the work, and
	 * the scheduling on the way out.  Charged to whatever trap_handler
	 * recorded as the way in; the number is already computed here, so the
	 * division by way in costs one add.
	 */
	if (p == proc_addr(KERNEL))
		KTRACE_LEAVE(tsc_delta);

	if (kbill_ipc) {
		kbill_ipc->p_kipc_cycles += tsc_delta;
		kbill_ipc = NULL;
	}

	if (kbill_kcall) {
		kbill_kcall->p_kcall_cycles += tsc_delta;
		kbill_kcall = NULL;
	}

	/*
	 * CPU average accounting happens here rather than in the generic
	 * clock handler, so that time spent in the kernel is counted and so
	 * that a process with a lot of short activity - one that burns real
	 * CPU but is never the one running when a tick arrives - is counted
	 * too. The loop is a loop because a tick's worth of counts may have
	 * accumulated more than once; in practice it runs zero or one times.
	 *
	 * The process's user and system time are charged from the same count,
	 * for the same reason: on this port such a process is not merely
	 * unlucky with the tick but never sees one - see charge_tick().
	 */
	tpt = tsc_per_tick[cpu];

	p->p_tick_cycles += tsc_delta;
	while (tpt > 0 && p->p_tick_cycles >= tpt) {
		p->p_tick_cycles -= tpt;
		cpuavg_increment(&p->p_cpuavg, kclockinfo.uptime, system_hz);
		charge_tick(p);
	}

	/*
	 * Take the cycles just spent out of what is left of this process's
	 * quantum. The kernel tasks have no quantum to spend, but their time
	 * is still counted for the machine as a whole.
	 */
	if (p->p_endpoint >= 0) {
		/* On MINIX3, the "system" counter covers system processes. */
		if (p->p_priv != priv_addr(USER_PRIV_ID))
			counter = CP_SYS;
		else if (p->p_misc_flags & MF_NICED)
			counter = CP_NICE;
		else
			counter = CP_USER;

#if DEBUG_RACE
		p->p_cpu_time_left = 0;
#else
		if (tsc_delta < p->p_cpu_time_left)
			p->p_cpu_time_left -= tsc_delta;
		else
			p->p_cpu_time_left = 0;
#endif
	} else {
		/* On MINIX3, the "interrupts" counter covers the kernel. */
		if (p->p_endpoint == IDLE)
			counter = CP_IDLE;
		else
			counter = CP_INTR;
	}

	tsc_per_state[cpu][counter] += tsc_delta;

	*__tsc_ctr_switch = tsc;

#ifdef CONFIG_SMP
	if (must_bkl_unlock)
		bkl_unlock_watched();
#endif
}

/*===========================================================================*
 *				context_stop_idle			     *
 *===========================================================================*/
/*
 * The same, for a core coming out of idle.
 *
 * Separate because idle() is the one place that leaves the kernel without a
 * process to come back to: it stops the account for KERNEL and halts, so the
 * interrupt that wakes the core has to charge the idle process and, on the
 * way, take the big kernel lock back.
 */
void
context_stop_idle(void)
{
	int is_idle;
#ifdef CONFIG_SMP
	unsigned cpu = cpuid;
#else
	unsigned cpu = 0;
#endif

	is_idle = get_cpu_var(cpu, cpu_is_idle);
	get_cpu_var(cpu, cpu_is_idle) = 0;

	context_stop(get_cpulocal_var_ptr(idle_proc));

	/*
	 * A core that went idle may have stopped its timer - the secondaries
	 * do, since the boot core keeps the time for everyone - so it has to
	 * be armed again before anything is scheduled here.
	 */
	if (is_idle)
		restart_local_timer();
}

/*===========================================================================*
 *				cpu_load				     *
 *===========================================================================*/
short
cpu_load(void)
{
	/*
	 * Percentage of the time since the last call that was not spent in
	 * the idle process. Read by the scheduler through
	 * m_krn_lsys_schedule.acnt_cpu_load when a process runs out of
	 * quantum.
	 */
	u64_t current_tsc, *current_idle;
	u64_t tsc_delta, idle_delta, busy;
	u64_t *last_tsc, *last_idle;
	struct proc *idle;
	short load;
#ifdef CONFIG_SMP
	unsigned cpu = cpuid;
#endif

	last_tsc = get_cpu_var_ptr(cpu, cpu_last_tsc);
	last_idle = get_cpu_var_ptr(cpu, cpu_last_idle);

	idle = get_cpu_var_ptr(cpu, idle_proc);
	read_tsc_64(&current_tsc);
	current_idle = &idle->p_cycles;

	if (*last_tsc) {
		tsc_delta = current_tsc - *last_tsc;
		idle_delta = *current_idle - *last_idle;

		busy = tsc_delta - idle_delta;
		busy = busy * 100;
		load = ex64lo(busy / tsc_delta);

		if (load > 100)
			load = 100;
	} else {
		/* First call: no interval to measure over yet. */
		load = 0;
	}

	*last_tsc = current_tsc;
	*last_idle = *current_idle;

	return load;
}

/*===========================================================================*
 *				get_randomness				     *
 *===========================================================================*/
void
get_randomness(struct k_randomness *rand, int source)
{
	/*
	 * Called from the generic interrupt handler for every interrupt that
	 * is forwarded to a driver, to timestamp the event for /dev/random.
	 * What is random about it is not the counter - that is a clock - but
	 * when the interrupt arrived relative to it: device jitter, measured
	 * with the finest ruler the machine has.
	 */
	struct k_randomness_bin *bin;
	u64_t tsc;
	int nr;

	if (source < 0)
		return;

	nr = source % RANDOM_SOURCES;
	bin = &rand->bin[nr];

	read_tsc_64(&tsc);

	/*
	 * The low bits only: the high ones move predictably with time and
	 * would just dilute the buffer. rand_t is 16 bits wide.
	 */
	bin->r_buf[bin->r_next] = (rand_t)tsc;

	if (bin->r_size < RANDOM_ELEMENTS)
		bin->r_size++;

	bin->r_next = (bin->r_next + 1) % RANDOM_ELEMENTS;
}
