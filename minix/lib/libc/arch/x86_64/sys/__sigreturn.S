/* This routine is the low-level code for returning from signals.   */
/* It calls _sigreturn, which is the normal "system call" routine. */
/* Both __sigreturn and _sigreturn are needed. */
#include <machine/asm.h>

/*
 * The signal handler returns here, which leaves the stack pointer at sf_scp
 * of the frame the kernel built (struct sigframe_sigcontext in
 * <machine/frame.h>) and aligned to 16.  sigreturn() does not come back.
 */
IMPORT(sigreturn)
ENTRY(__sigreturn)
	movq	(%rsp), %rdi		/* sigreturn(sf_scp) */
	call	PIC_PLT(_C_LABEL(sigreturn))
	hlt
END(__sigreturn)
