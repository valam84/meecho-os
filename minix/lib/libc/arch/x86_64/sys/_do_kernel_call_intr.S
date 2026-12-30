#include <minix/ipcconst.h>
#include <machine/asm.h>

ENTRY(_do_kernel_call_intr)
	/* rdi already holds the message pointer */
	movl	$KERVEC_INTR, %eax
	syscall
	ret
END(_do_kernel_call_intr)
