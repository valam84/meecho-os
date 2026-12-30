/*
 * The local APIC: a place for message-signalled interrupts to arrive, and how
 * the CPUs of one machine start, interrupt and - all but the first, which has
 * the interval timer - time themselves.
 *
 * With MSI a PCI device interrupts by writing a vector number to an address,
 * and that address is the local APIC.  No wire is involved, so none of what
 * firmware knows about wires - in ACPI's bytecode, or in an "interrupt line"
 * register that a UEFI machine often leaves at a guess - has to be known.  The
 * 8259 pair stays in charge of the ISA lines (timer, keyboard, serial port),
 * and its output reaches the first processor through the APIC's LINT0 pin.
 * Every device interrupts that one CPU, which is where the drivers run.
 *
 * To the rest of the kernel these are IRQs MSI_IRQ_FIRST and up.  The PCI
 * server hands them out: it programs the device, with the address it finds in
 * struct machine, and grants the driver the IRQ.
 */

#include "kernel/kernel.h"

#include <assert.h>
#include <machine/interrupt.h>
#include <machine/vm.h>

#include "arch_proto.h"
#include "hw_intr.h"

#define MSR_APIC_BASE		0x1b
#define   APIC_BASE_X2		(1UL << 10)
#define   APIC_BASE_ENABLE	(1UL << 11)
#define   APIC_BASE_ADDR	0x000ffffffffff000UL
#define MSR_X2APIC		0x800	/* + register offset / 16 */

/* Registers, by their offset in the memory-mapped form. */
#define LAPIC_ID		0x020
#define LAPIC_TPR		0x080
#define LAPIC_EOI		0x0b0
#define LAPIC_SVR		0x0f0
#define   SVR_ENABLE		0x100
#define LAPIC_ICR_LOW		0x300
#define   ICR_ASSERT		0x04000
#define   ICR_SELF		0x40000
#define   ICR_PENDING		0x01000
#define LAPIC_ICR_HIGH		0x310
#define LAPIC_LVT_TIMER		0x320
#define LAPIC_LINT0		0x350
#define LAPIC_LINT1		0x360
#define LAPIC_LVT_ERROR		0x370
#define   LVT_NMI		0x00400
#define   LVT_EXTINT		0x00700
#define   LVT_MASKED		0x10000
#define LAPIC_TIMER_COUNT	0x380		/* from here down to zero */
#define LAPIC_TIMER_NOW		0x390
#define LAPIC_TIMER_DIV		0x3e0
#define   TIMER_DIV_16		0x3

/* The page before the frame buffer's window; see fbcon_mb.c. */
#define LAPIC_WINDOW		(KERNEL_VA_OFFSET + (507UL << 30))

#define MSI_ADDRESS		0xfee00000U	/* | destination << 12 */

static int x2apic, present, usable;
static u64_t timer_hz;

/*
 * A message cannot be held back at the APIC, so masking is a note to
 * ourselves: one that arrives meanwhile is remembered and sent again, by the
 * processor to itself, on unmasking.
 */
static u8_t masked[NR_IRQ_VECTORS], pending[NR_IRQ_VECTORS];

static u32_t
lapic_read(unsigned reg)
{
	if (x2apic)
		return (u32_t)rdmsr(MSR_X2APIC + reg / 16);
	return *(volatile u32_t *)(LAPIC_WINDOW + reg);
}

static void
lapic_write(unsigned reg, u32_t v)
{
	if (x2apic)
		wrmsr(MSR_X2APIC + reg / 16, v);
	else
		*(volatile u32_t *)(LAPIC_WINDOW + reg) = v;
}

/* What pg_mapkernel() is to map, uncached, and where; zero for nothing. */
phys_bytes
lapic_window(phys_bytes *pa, vir_bytes *va)
{
	u32_t r[4];
	u64_t base;

	cpuid_count(1, 0, r);
	if (!(r[3] & (1 << 9)))
		return 0;

	base = rdmsr(MSR_APIC_BASE);
	present = 1;
	x2apic = (base & (APIC_BASE_X2 | APIC_BASE_ENABLE)) ==
	    (APIC_BASE_X2 | APIC_BASE_ENABLE);
	if (x2apic)
		return 0;

	*pa = base & APIC_BASE_ADDR;
	*va = LAPIC_WINDOW;
	return AMD64_PAGE_SIZE;
}

void
lapic_init(void)
{
	int i;

	for (i = MSI_IRQ_FIRST; i < NR_IRQ_VECTORS; i++)
		masked[i] = 1;

	if (!present)
		return;

	wrmsr(MSR_APIC_BASE, rdmsr(MSR_APIC_BASE) | APIC_BASE_ENABLE);
	lapic_write(LAPIC_SVR, SVR_ENABLE | SPURIOUS_VECTOR);
	if (!(lapic_read(LAPIC_SVR) & SVR_ENABLE))
		return;			/* disabled for good by the firmware */

	lapic_write(LAPIC_LVT_TIMER, LVT_MASKED);
	lapic_write(LAPIC_LVT_ERROR, LVT_MASKED);
	lapic_write(LAPIC_LINT0, LVT_EXTINT);
	lapic_write(LAPIC_LINT1, LVT_NMI);
	lapic_write(LAPIC_TPR, 0);

	usable = 1;

	/* A message has eight bits for its destination, and 255 is "all". */
	if (lapic_id() < 255)
		machine.msi_address = MSI_ADDRESS | lapic_id() << 12;
}

u32_t
lapic_id(void)
{
	u32_t id = lapic_read(LAPIC_ID);

	return x2apic ? id : id >> 24;
}

#ifdef CONFIG_SMP
int
lapic_usable(void)
{
	return usable;
}

/* On a CPU that comes later: as the first one's, without the 8259. */
void
lapic_ap_init(void)
{
	u64_t base = rdmsr(MSR_APIC_BASE) | APIC_BASE_ENABLE;

	wrmsr(MSR_APIC_BASE, base);
	if (x2apic)
		wrmsr(MSR_APIC_BASE, base | APIC_BASE_X2);

	lapic_write(LAPIC_SVR, SVR_ENABLE | SPURIOUS_VECTOR);
	lapic_write(LAPIC_LVT_TIMER, LVT_MASKED);
	lapic_write(LAPIC_LVT_ERROR, LVT_MASKED);
	lapic_write(LAPIC_LINT0, LVT_MASKED);
	lapic_write(LAPIC_LINT1, LVT_NMI);
	lapic_write(LAPIC_TPR, 0);
}

/* Interrupt the CPU with that id, or start it. */
void
lapic_ipi(u32_t id, u32_t what)
{
	/* What this CPU has written the other one is to find. */
	barrier();

	if (x2apic) {
		wrmsr(MSR_X2APIC + LAPIC_ICR_LOW / 16, (u64_t)id << 32 | what);
		return;
	}
	while (lapic_read(LAPIC_ICR_LOW) & ICR_PENDING)
		arch_pause();
	lapic_write(LAPIC_ICR_HIGH, id << 24);
	lapic_write(LAPIC_ICR_LOW, what);
}

/*
 * The timer counts some clock of the chipset's, the same on every CPU, whose
 * rate is only found by looking.  A hundredth of a second, once.
 */
void
lapic_timer_calibrate(void)
{
	u64_t from, now, tsc_hz = tsc_freq();
	u32_t left;

	lapic_write(LAPIC_TIMER_DIV, TIMER_DIV_16);
	lapic_write(LAPIC_TIMER_COUNT, 0xffffffff);
	from = rdtsc_ordered();
	do
		now = rdtsc_ordered();
	while (now - from < tsc_hz / 100);
	left = lapic_read(LAPIC_TIMER_NOW);
	lapic_write(LAPIC_TIMER_COUNT, 0);

	timer_hz = (u64_t)(0xffffffff - left) * tsc_hz / (now - from);
}

/* One interrupt, so many cycles of the processor's counter from now. */
void
lapic_timer_once(u64_t tsc_ticks)
{
	u64_t count = tsc_ticks / (tsc_freq() / 1000) * (timer_hz / 1000);

	lapic_write(LAPIC_TIMER_DIV, TIMER_DIV_16);
	lapic_write(LAPIC_LVT_TIMER, TIMER_VECTOR);
	lapic_write(LAPIC_TIMER_COUNT, MIN(MAX(count, 1), 0xffffffff));
}

void
lapic_timer_stop(void)
{
	lapic_write(LAPIC_LVT_TIMER, LVT_MASKED);
	lapic_write(LAPIC_TIMER_COUNT, 0);
}
#endif

void
lapic_mask(int irq)
{
	masked[irq] = 1;
}

void
lapic_unmask(int irq)
{
	masked[irq] = 0;
	if (pending[irq]) {
		pending[irq] = 0;
		lapic_write(LAPIC_ICR_LOW,
		    ICR_SELF | ICR_ASSERT | VECTOR(irq));
	}
}

void
lapic_ack(void)
{
	lapic_write(LAPIC_EOI, 0);
}

void
lapic_dispatch(int irq)
{
	assert(irq >= MSI_IRQ_FIRST && irq < NR_IRQ_VECTORS);

	if (masked[irq]) {
		pending[irq] = 1;
		lapic_ack();
		return;
	}
	irq_handle(irq);
}
