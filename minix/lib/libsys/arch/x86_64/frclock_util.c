/*
 * The free-running clock on x86-64 is the time stamp counter. The processors
 * this port runs on have it at a constant rate, the same on every core, so
 * it needs no more than names: the calibrated rate comes from tsc_util.c.
 */
#include <minix/minlib.h>
#include <minix/sysutil.h>
#include <assert.h>

u32_t
frclock_64_to_micros(u64_t tsc)
{
	return tsc_64_to_micros(tsc);
}

void
read_frclock_64(u64_t *frclk)
{
	assert(frclk);
	read_tsc_64(frclk);
}

u64_t
delta_frclock_64(u64_t base, u64_t cur)
{
	return cur - base;
}
