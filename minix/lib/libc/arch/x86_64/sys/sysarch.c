/*
 * sysarch(2), as far as anybody has needed it: the GS segment base, under
 * the names NetBSD gives it.  The kernel does it in a trap of its own, like
 * _lwp_setprivate(), and sends no message.
 */
#include <sys/types.h>
#include <machine/sysarch.h>
#include <minix/ipcconst.h>
#include <errno.h>

static long
trap(long number, unsigned long arg)
{
	long r;

	__asm__ volatile("syscall" : "=a"(r) : "a"(number), "D"(arg)
	    : "rcx", "r11", "memory");
	return r;
}

int
sysarch(int number, void *args)
{
	long r;

	switch (number) {
	case X86_SET_GSBASE:
		r = trap(SETGSBASE_INTR, *(unsigned long *)args);
		if (r != 0) {
			errno = EINVAL;
			return -1;
		}
		return 0;
	case X86_GET_GSBASE:
		*(unsigned long *)args = trap(GETGSBASE_INTR, 0);
		return 0;
	default:
		errno = EINVAL;
		return -1;
	}
}
