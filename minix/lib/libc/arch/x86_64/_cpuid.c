#include <sys/types.h>
#include <minix/minlib.h>

/* The cpuid instruction: the four registers go in and come out. */
void
_cpuid(u32_t *eax, u32_t *ebx, u32_t *ecx, u32_t *edx)
{

	__asm__ volatile("cpuid"
	    : "+a" (*eax), "+b" (*ebx), "+c" (*ecx), "+d" (*edx));
}
