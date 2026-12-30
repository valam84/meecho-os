/*
 * The pair of 8259 interrupt controllers: sixteen lines, one CPU.
 *
 * Every PC still has them or something that behaves like them.  IRQs above
 * theirs are messages to the local APIC (lapic.c), which this file passes on.
 */

#include "kernel/kernel.h"

#include <machine/interrupt.h>

#include "arch_proto.h"
#include "hw_intr.h"

#define NR_PIC_LINES	16

#define ICW1_INIT	0x11	/* edge triggered, cascaded, ICW4 follows */
#define ICW4_8086	0x01	/* 8086 mode, normal end of interrupt */
#define OCW3_READ_ISR	0x0b	/* next read: what is in service */

/* What is masked, so that masking does not have to read it back. */
static u16_t pic_masked = 0xffff & ~(1 << CASCADE_IRQ);

static void
write_masks(int irq)
{
	if (irq < 8)
		outb(INT_CTLMASK, pic_masked & 0xff);
	else
		outb(INT2_CTLMASK, pic_masked >> 8);
}

int
intr_init(const int auto_eoi)
{
	/* The firmware has the lines on the processor's own exceptions. */
	outb(INT_CTL, ICW1_INIT);
	outb(INT2_CTL, ICW1_INIT);
	outb(INT_CTLMASK, IRQ0_VECTOR);
	outb(INT2_CTLMASK, IRQ0_VECTOR + 8);
	outb(INT_CTLMASK, 1 << CASCADE_IRQ);
	outb(INT2_CTLMASK, CASCADE_IRQ);
	outb(INT_CTLMASK, ICW4_8086);
	outb(INT2_CTLMASK, ICW4_8086);

	write_masks(0);
	write_masks(8);

	lapic_init();

	return OK;
}

void
hw_intr_mask(int irq)
{
	if (irq >= MSI_IRQ_FIRST)
		lapic_mask(irq);
	if (irq >= NR_PIC_LINES)
		return;
	pic_masked |= 1 << irq;
	write_masks(irq);
}

void
hw_intr_unmask(int irq)
{
	if (irq >= MSI_IRQ_FIRST)
		lapic_unmask(irq);
	if (irq >= NR_PIC_LINES)
		return;
	pic_masked &= ~(1 << irq);
	write_masks(irq);
}

void
hw_intr_disable_all(void)
{
	pic_masked = 0xffff;
	write_masks(0);
	write_masks(8);
}

void
hw_intr_ack(int irq)
{
	if (irq >= NR_PIC_LINES) {
		lapic_ack();
		return;
	}
	if (irq >= 8)
		outb(INT2_CTL, END_OF_INT);
	outb(INT_CTL, END_OF_INT);
}

/*===========================================================================*
 *				pic_dispatch				     *
 *===========================================================================*/
void
pic_dispatch(int irq)
{
	if (irq >= NR_PIC_LINES) {
		if (irq >= MSI_IRQ_FIRST)
			lapic_dispatch(irq);
		else
			lapic_ack();	/* a vector nobody was given */
		return;
	}

	/*
	 * The last line of each controller doubles as "something was there
	 * and has gone".  Then the line is not in service and must not be
	 * acknowledged - except that the first controller did see the second
	 * one interrupt.
	 */
	if (irq == 7 || irq == 15) {
		int port = irq == 7 ? INT_CTL : INT2_CTL;

		outb(port, OCW3_READ_ISR);
		if (!(inb(port) & 0x80)) {
			if (irq == 15)
				outb(INT_CTL, END_OF_INT);
			return;
		}
	}

	irq_handle(irq);
}
