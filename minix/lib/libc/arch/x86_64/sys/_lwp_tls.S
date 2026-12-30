/*
 * The thread pointer: the base of the FS segment, which thread-local storage
 * is found through (variant II - the block of the running thread ends where
 * the pointer points, and the word there is the pointer itself).  User mode
 * may not write the base on every processor, so the kernel does it, in a
 * trap of its own that sends no message to anybody.
 *
 *	void	 _lwp_setprivate(void *);
 *	void	*_lwp_getprivate(void);
 */
#include <minix/ipcconst.h>
#include <machine/asm.h>

ENTRY(_lwp_setprivate)
	movl	$SETFSBASE_INTR, %eax
	syscall
	ret
END(_lwp_setprivate)

ENTRY(_lwp_getprivate)
	movq	%fs:0, %rax
	ret
END(_lwp_getprivate)
