/*
 * Stopping: idling the processor, and taking the machine down.
 */

#include "kernel/kernel.h"

#include <assert.h>
#include <sys/reboot.h>

#include <machine/vm.h>

#include "kernel/fbcon.h"
#include "archconst.h"
#include "arch_proto.h"
#include "direct_utils.h"

#define PANIC_SECONDS	30	/* for a person to read the screen */
#define STR(x)		STR1(x)
#define STR1(x)		#x

/*
 * Wait for an interrupt.  STI takes effect after the instruction that
 * follows it, so an interrupt cannot slip in between and leave the processor
 * halted with nothing to wake it.  The interrupt's handler does not come
 * back here; see trap_from_kernel in vectors.S.  An NMI does.
 */
void
halt_cpu(void)
{
	__asm__ volatile("sti; hlt; cli" ::: "memory");
}

/*===========================================================================*
 *				reset					     *
 *===========================================================================*/
__dead void
reset(void)
{
	struct {
		u16_t limit;
		u64_t base;
	} __attribute__((packed)) no_idt = { 0, 0 };
	int i;

	/* The chipset's reset register, present since the first PCI PCs. */
	outb(0xcf9, 0x02);
	outb(0xcf9, 0x06);
	busy_delay_ms(50);

	/* The keyboard controller, whose spare output is the reset line. */
	for (i = 0; i < 1000 && (inb(0x64) & 0x02); i++)
		busy_delay_ms(1);
	outb(0x64, 0xfe);
	busy_delay_ms(50);

	/* An exception with no table to look it up in. */
	__asm__ volatile("lidt %0; int3" :: "m"(no_idt));
	for (;;)
		__asm__ volatile("cli; hlt");
}

/*===========================================================================*
 *				poweroff				     *
 *===========================================================================*/
static __dead void
poweroff(void)
{
	u32_t r[4];

	/*
	 * Switching a PC off is an ACPI matter, and the values to write are
	 * in tables only the acpi service reads.  QEMU's are known.  The
	 * port means nothing to a real machine, so ask whether this is one.
	 */
	cpuid_count(1, 0, r);
	if (r[2] & (1U << 31)) {
		outw(0x604, 0x2000);		/* q35 and pc */
		outw(0xb004, 0x2000);		/* Bochs, older QEMU */
		busy_delay_ms(50);
	}

	direct_print("It is now safe to switch the machine off.\n");
	for (;;)
		__asm__ volatile("cli; hlt");
}

__dead void
arch_shutdown(int how)
{
	int i;

	/* The last words are the kernel's, whoever had the screen. */
	fbcon_owned(0);

	if ((how & RB_POWERDOWN) == RB_POWERDOWN)
		poweroff();

	if (how & RB_HALT) {
		direct_print("The system is halted.\n");
		for (;;)
			__asm__ volatile("cli; hlt");
	}

	/*
	 * Most PCs have no serial port for a log: what the panic said is on
	 * the screen or nowhere, and a reset wipes it at once.
	 */
	if (kinfo.minix_panicing && fbcon_present()) {
		direct_print("Restarting in " STR(PANIC_SECONDS)
		    " seconds.\n");
		for (i = 0; i < PANIC_SECONDS * 1000; i++)
			busy_delay_ms(1);
	}

	reset();
}
