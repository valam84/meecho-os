/* Interrupt numbers and hardware vectors. */

#ifndef _INTERRUPT_H
#define _INTERRUPT_H

/* 8259A interrupt controller ports. */
#define INT_CTL         0x20	/* I/O port for interrupt controller */
#define INT_CTLMASK     0x21	/* setting bits in this port disables ints */
#define INT2_CTL        0xA0	/* I/O port for second interrupt controller */
#define INT2_CTLMASK    0xA1	/* setting bits in this port disables ints */
#define END_OF_INT      0x20	/* code used to re-enable after an interrupt */

/*
 * Interrupt vectors.  0-31 belong to the processor, every IRQ line gets the
 * vector IRQ0_VECTOR + irq, and the top of the table is the kernel's own:
 * the local APIC's timer, the inter-processor interrupts, the spurious one.
 */
#define DIVIDE_VECTOR      0	/* divide error */
#define DEBUG_VECTOR       1	/* single step (trace) */
#define NMI_VECTOR         2	/* non-maskable interrupt */
#define BREAKPOINT_VECTOR  3	/* software breakpoint */
#define OVERFLOW_VECTOR    4	/* from INTO */
#define IRQ0_VECTOR        0x30

#define NR_IRQ_VECTORS    128

/* Up to here IRQs are wires; from here on they are messages (MSI), which the
 * PCI server gives to devices.  See struct machine, msi_address. */
#define MSI_IRQ_FIRST      32

/* From a CPU's own local APIC, or another's. */
#define TIMER_VECTOR       0xf0
#define IPI_SCHED_VECTOR   0xf1
#define IPI_HALT_VECTOR    0xf2

/* The local APIC's "it was here and has gone": not to be acknowledged. */
#define SPURIOUS_VECTOR    0xff

/* ISA interrupt lines. */
#define CLOCK_IRQ          0
#define KEYBOARD_IRQ       1
#define CASCADE_IRQ        2	/* cascade enable for 2nd AT controller */
#define ETHER_IRQ          3	/* default ethernet interrupt vector */
#define SECONDARY_IRQ      3	/* RS232 interrupt vector for port 2 */
#define RS232_IRQ          4	/* RS232 interrupt vector for port 1 */
#define XT_WINI_IRQ        5	/* xt winchester */
#define FLOPPY_IRQ         6	/* floppy disk */
#define PRINTER_IRQ        7
#define SPURIOUS_IRQ       7
#define CMOS_CLOCK_IRQ     8
#define KBD_AUX_IRQ       12	/* AUX (PS/2 mouse) port in kbd controller */
#define AT_WINI_0_IRQ     14	/* at winchester controller 0 */
#define AT_WINI_1_IRQ     15	/* at winchester controller 1 */

#define VECTOR(irq)	(IRQ0_VECTOR + (irq))

#endif /* _INTERRUPT_H */
