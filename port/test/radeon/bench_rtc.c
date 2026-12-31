/*
 * For qemu-radeon-fb.py only: the played card cannot interrupt, so the PC's
 * clock chip does it for it, 64 times a second (IRQ 8).  The driver's own
 * functions are wrapped by the linker (--wrap) and called as they are.
 */
#include <minix/drivers.h>
#include <minix/sysutil.h>

#include "radeon.h"

int __real_radeon_open(struct radeon *rd, int *irq);
void __real_radeon_irq_start(struct radeon *rd, int msi);
unsigned __real_radeon_irq_take(struct radeon *rd);
void __real_radeon_irq_stop(struct radeon *rd);
int __wrap_radeon_open(struct radeon *rd, int *irq);
void __wrap_radeon_irq_start(struct radeon *rd, int msi);
unsigned __wrap_radeon_irq_take(struct radeon *rd);
void __wrap_radeon_irq_stop(struct radeon *rd);

static u32_t
cmos(int reg)
{
	u32_t v = 0;

	(void)sys_outb(0x70, reg);
	(void)sys_inb(0x71, &v);
	return v;
}

static void
periodic(int on)
{
	u32_t b = cmos(0xb) & 0x8f;

	(void)sys_outb(0x70, 0xa);
	(void)sys_outb(0x71, 0x2a);		/* 64 Hz */
	(void)sys_outb(0x70, 0xb);
	(void)sys_outb(0x71, on ? b | 0x40 : b);
	(void)cmos(0xc);
}

int
__wrap_radeon_open(struct radeon *rd, int *irq)
{
	int r = __real_radeon_open(rd, irq);

	if (irq != NULL)
		*irq = 8;
	return r;
}

void
__wrap_radeon_irq_start(struct radeon *rd, int msi)
{
	__real_radeon_irq_start(rd, msi);
	periodic(1);
}

unsigned
__wrap_radeon_irq_take(struct radeon *rd)
{
	(void)cmos(0xc);
	return __real_radeon_irq_take(rd);
}

void
__wrap_radeon_irq_stop(struct radeon *rd)
{
	periodic(0);
	__real_radeon_irq_stop(rd);
}
