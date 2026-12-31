#ifndef __HW_INTR_X86_64_H__
#define __HW_INTR_X86_64_H__

#include "kernel/kernel.h"

void irq_handle(int irq);

void hw_intr_mask(int irq);
void hw_intr_unmask(int irq);
void hw_intr_disable_all(void);
void hw_intr_ack(int irq);

/* Told that the interrupt is over last, with the line masked if a handler is
 * still at work: a level-triggered line then has no chance to raise a second
 * interrupt that is gone by the time it is asked about. */
#define hw_intr_used(irq)
#define hw_intr_not_used(irq)

/* Acknowledged on the way in; see trap.c. */
#define ipi_ack()	do { } while (0)

#endif
