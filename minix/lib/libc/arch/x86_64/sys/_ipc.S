#include <minix/ipcconst.h>
#include <machine/asm.h>

/**========================================================================* */
/*                           IPC assembly routines			  * */
/**========================================================================* */

/*
 * Register roles are those of <machine/ipcconst.h>: rax carries the call
 * number and returns the result, rdi the endpoint, rsi the message; the IPC
 * status comes back in rdx.  Those are the first two argument registers, so
 * most of these have nothing to move.
 */

ENTRY(_ipc_send_intr)
	movl	$SEND, %eax		/* _ipc_send(dest, ptr) */
	syscall
	ret
END(_ipc_send_intr)

ENTRY(_ipc_receive_intr)
	movq	%rdx, %r8		/* the kernel keeps r8 */
	movl	$RECEIVE, %eax		/* _ipc_receive(src, ptr, status) */
	syscall
	movl	%edx, (%r8)		/* *status = IPC status (an int) */
	ret
END(_ipc_receive_intr)

ENTRY(_ipc_sendrec_intr)
	movl	$SENDREC, %eax		/* _ipc_sendrec(srcdest, ptr) */
	syscall
	ret
END(_ipc_sendrec_intr)

ENTRY(_ipc_notify_intr)
	movl	$NOTIFY, %eax		/* _ipc_notify(dst) */
	syscall
	ret
END(_ipc_notify_intr)

ENTRY(_ipc_sendnb_intr)
	movl	$SENDNB, %eax		/* _ipc_sendnb(dest, ptr) */
	syscall
	ret
END(_ipc_sendnb_intr)

ENTRY(_ipc_senda_intr)
	xchgq	%rdi, %rsi		/* rdi = count, rsi = table */
	movl	$SENDA, %eax		/* _ipc_senda(table, count) */
	syscall
	ret
END(_ipc_senda_intr)
