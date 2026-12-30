#include <sys/types.h>
#include <minix/minlib.h>

/*
 * Read the time stamp counter.  Every processor this port can run on that is
 * less than fifteen years old has an invariant one: a fixed rate, whatever
 * the core's clock does.
 */
void
read_tsc(u32_t *hi, u32_t *lo)
{

	__asm__ volatile("rdtsc" : "=a" (*lo), "=d" (*hi));
}
