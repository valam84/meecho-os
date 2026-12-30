#include <machine/asm.h>
#include <ucontextoffsets.h>

IMPORT(getuctx)
IMPORT(setuctx)
IMPORT(resumecontext)
IMPORT(__errno)

/*
 * What has to be saved is what the calling convention makes the callee's:
 * rbx, rbp, r12-r15 and the stack pointer.  No SSE register is among them,
 * so _UC_IGNFPU loses nothing here.  setcontext() loads the six argument
 * registers as well, because makecontext() passes the arguments in them.
 */

/* int getcontext(ucontext_t *ucp)
 *	Initialise the structure pointed to by ucp to the current user context
 *	of the calling thread. */
ENTRY(getcontext)
ALTENTRY(_getcontext)
	/* In case a process does not use the FPU and is neither interested in
	 * saving its signal mask, then we can skip the context switch to
	 * PM and kernel altogether and only save general-purpose registers. */

	testq	%rdi, %rdi		/* ucp == NULL? */
	jz	8f

	movl	UC_FLAGS(%rdi), %eax
	andl	$(_UC_IGNFPU|_UC_IGNSIGM), %eax
	cmpl	$(_UC_IGNFPU|_UC_IGNSIGM), %eax
	je	1f			/* ignore both, skip getuctx */

	pushq	%rdi
	call	PIC_PLT(_C_LABEL(getuctx))	/* getuctx(ucp) */
	popq	%rdi

1:	/* Save the context, as it will be once this function has returned. */
	movq	(%rsp), %rax
	movq	%rax, PC(%rdi)
	leaq	8(%rsp), %rax
	movq	%rax, SP(%rdi)
	movq	%rbp, BP(%rdi)
	movq	%rbx, BX(%rdi)
	movq	%r12, R12(%rdi)
	movq	%r13, R13(%rdi)
	movq	%r14, R14(%rdi)
	movq	%r15, R15(%rdi)
	movl	$MCF_MAGIC, MAGIC(%rdi)
	xorl	%eax, %eax
	movq	%rax, AX(%rdi)		/* getcontext returns 0 when resumed */
	ret

8:	movl	$EFAULT, %edx

	/* Set errno to edx and return -1. */
.Lerror:
	pushq	%rdx
	call	PIC_PLT(_C_LABEL(__errno))
	popq	%rdx
	movl	%edx, (%rax)
	movl	$-1, %eax
	ret
END(getcontext)


/* int setcontext(const ucontext_t *ucp)
 *	Restore the user context pointed to by ucp. A successful call to
 *	setcontext does not return; program execution resumes at the point
 *	specified by the ucp argument. If ucp was created with getcontext(),
 *	program execution continues as if the corresponding call of getcontext()
 *	had just returned. If ucp was created with makecontext(), program
 *	execution continues with the function passed to makecontext(). */
ENTRY(setcontext)
	movl	$EFAULT, %edx
	testq	%rdi, %rdi		/* ucp == NULL? */
	jz	.Lerror

	movl	$EINVAL, %edx
	cmpl	$MCF_MAGIC, MAGIC(%rdi)	/* is the context valid? */
	jne	.Lerror

	movl	UC_FLAGS(%rdi), %eax
	andl	$(_UC_IGNFPU|_UC_IGNSIGM), %eax
	cmpl	$(_UC_IGNFPU|_UC_IGNSIGM), %eax
	je	1f			/* Ignore both, so don't bother
					 * restoring FPU state and signal
					 * mask */

	pushq	%rdi
	call	PIC_PLT(_C_LABEL(setuctx))	/* setuctx(ucp) */
	popq	%rdi

1:	movq	BP(%rdi), %rbp
	movq	BX(%rdi), %rbx
	movq	R12(%rdi), %r12
	movq	R13(%rdi), %r13
	movq	R14(%rdi), %r14
	movq	R15(%rdi), %r15
	movq	SI(%rdi), %rsi
	movq	DX(%rdi), %rdx
	movq	CX(%rdi), %rcx
	movq	R8(%rdi), %r8
	movq	R9(%rdi), %r9
	movq	AX(%rdi), %rax
	movq	SP(%rdi), %rsp
	movq	PC(%rdi), %r11
	movq	DI(%rdi), %rdi
	jmp	*%r11
END(setcontext)


/* void ctx_start()
 *	Where a function started by makecontext() returns to. makecontext()
 *	put the ucp in rbx, which is callee-saved. The call to resumecontext
 *	will start the next context in the linked list (or exit the program if
 *	there is no context). */
ENTRY(ctx_start)
	movq	%rbx, %rdi
	andq	$~15, %rsp		/* whatever the arguments left */
	call	PIC_PLT(_C_LABEL(resumecontext))
	hlt
END(ctx_start)
