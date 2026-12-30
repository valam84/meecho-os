#include <minix/ipcconst.h>
#include <machine/asm.h>

ENTRY(ipc_minix_kerninfo)
	movq	%rdi, %r8		/* the out pointer; the kernel keeps r8 */
	xorl	%edi, %edi
	xorl	%esi, %esi
	movl	$MINIX_KERNINFO, %eax
	syscall
	movq	%rdx, (%r8)		/* the answer is in the status register */
	ret
END(ipc_minix_kerninfo)
