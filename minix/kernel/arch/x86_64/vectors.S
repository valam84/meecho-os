/*
 * Every way into the kernel and the one way out.
 *
 * TSS.rsp0 points at the end of p_reg of the running process, so for an
 * interrupt or exception from user mode the processor itself starts filling
 * the process's saved registers, and the stub finishes the job in place.
 * SYSCALL pushes nothing, so its path fetches the same address through GS
 * and builds the same frame by hand.  Nothing is copied on any crossing.
 *
 * The kernel then runs on this CPU's own stack, always from the top: an
 * entry from user mode never returns here, it leaves through
 * switch_to_user() to whatever process is next.
 *
 * GS: in user mode the process's (p_seg.p_gsbase, always in the lower half),
 * in the kernel struct cpu_area.  SWAPGS exchanges them, once on the way in and once on the way
 * out, and the saved CS says whether it is due.
 */

#include "archconst.h"

	.text

	.macro	push_regs
	pushq	%rdi
	pushq	%rsi
	pushq	%rdx
	pushq	%rcx
	pushq	%rax
	pushq	%r8
	pushq	%r9
	pushq	%r10
	pushq	%r11
	pushq	%rbx
	pushq	%rbp
	pushq	%r12
	pushq	%r13
	pushq	%r14
	pushq	%r15
	.endm

	.macro	pop_regs
	popq	%r15
	popq	%r14
	popq	%r13
	popq	%r12
	popq	%rbp
	popq	%rbx
	popq	%r11
	popq	%r10
	popq	%r9
	popq	%r8
	popq	%rax
	popq	%rcx
	popq	%rdx
	popq	%rsi
	popq	%rdi
	.endm

/* An interrupt gate leaves EFLAGS.AC as the process had it, and AC is what
 * switches SMAP off. */
	.macro	clear_ac
	cmpl	$0, cpu_smap(%rip)
	je	9f
	clac
9:
	.endm

/*
 * One stub per vector, 16 bytes apart so that the IDT can be filled with
 * arithmetic.  The processor pushes an error code for some exceptions; for
 * the rest the stub pushes a zero, so that every frame has the same shape.
 */
	.balign	16
	.globl	trap_stubs
trap_stubs:
	.set	vec, 0
	.rept	256
	.balign	16
	.if	(vec == 2) || (vec == 8) || (vec == 18)
	.if	vec != 8
	pushq	$0
	.endif
	pushq	$vec
	jmp	trap_paranoid
	.else
	.if	!((vec >= 10 && vec <= 14) || vec == 17 || vec == 21 || vec == 29 || vec == 30)
	pushq	$0
	.endif
	pushq	$vec
	jmp	trap_common
	.endif
	.set	vec, vec + 1
	.endr

	.balign	16
trap_common:
	testb	$3, 24(%rsp)			/* CS: whence? */
	jz	trap_from_kernel

	swapgs
	push_regs
	clear_ac
enter_from_user:
	movq	%rsp, %rdi			/* p_reg, that is, the process */
	movq	%gs:CPU_KSTACK, %rsp
	cld
	xorl	%ebp, %ebp
	call	trap_handler
	call	switch_to_user
	ud2

/*
 * From the kernel: either the interrupt that ends the halt in idle(), after
 * which nothing on this stack matters any more, or a fault, which is a
 * disaster unless it is in one of the message copies.
 */
trap_from_kernel:
	push_regs
	movq	%rsp, %rdi
	cld
	call	trap_handler_kernel
	testl	%eax, %eax
	jnz	1f
	pop_regs
	addq	$16, %rsp
	iretq
1:	movq	%gs:CPU_KSTACK, %rsp
	xorl	%ebp, %ebp
	call	switch_to_user
	ud2

/*
 * NMI, double fault, machine check: on a stack of their own, and possibly
 * between a SWAPGS and the change of CS that goes with it, so the only thing
 * that says whose GS is loaded is GS.
 */
trap_paranoid:
	push_regs
	cld
	xorl	%ebx, %ebx
	movl	$MSR_GS_BASE, %ecx
	rdmsr
	testl	%edx, %edx
	js	1f				/* upper half: the kernel's */
	swapgs
	incl	%ebx
1:	movq	%rsp, %rdi
	call	trap_handler_paranoid
	testl	%ebx, %ebx
	jz	2f
	swapgs
2:	pop_regs
	addq	$16, %rsp
	iretq

/*
 * SYSCALL: rip is in rcx and rflags in r11, rsp is still the process's, and
 * interrupts are off (SFMASK).
 */
	.balign	16
	.globl	syscall_entry
syscall_entry:
	swapgs
	movq	%rsp, %gs:CPU_USER_SP
	movq	%gs:CPU_FRAME_END, %rsp
	pushq	$USER_DS_SELECTOR
	pushq	%gs:CPU_USER_SP
	pushq	%r11
	pushq	$USER_CS_SELECTOR
	pushq	%rcx
	pushq	$0
	pushq	$TRAP_SYSCALL
	push_regs
	jmp	enter_from_user

/*
 * void restore_user_context(struct proc *p)
 *
 * The way out.  SYSRET when the process came in by SYSCALL and its frame has
 * not been rewritten since; it takes a fraction of IRET's time but restores
 * neither rcx nor r11, which SYSCALL had destroyed anyway.  Not with TF set,
 * where the trap would be taken one instruction late.  p_reg.pc is known to
 * be in the lower half: arch_finish_switch_to_user() saw to it, because both
 * instructions fault in kernel mode on an address that is not canonical.
 */
	.balign	16
	.globl	restore_user_context
restore_user_context:
	leaq	FRAME_SIZE(%rdi), %rax
	movq	%rax, %gs:CPU_FRAME_END
	movq	%gs:CPU_TSS, %rcx
	movq	%rax, TSS_RSP0(%rcx)

	movq	%rdi, %rsp
	cmpq	$TRAP_SYSCALL, FRAME_TRAPNO(%rsp)
	jne	1f
	testl	$(PSW_TF | PSW_RF), FRAME_PSW(%rsp)
	jnz	1f
	pop_regs
	movq	(FRAME_PC - FRAME_TRAPNO)(%rsp), %rcx
	movq	(FRAME_PSW - FRAME_TRAPNO)(%rsp), %r11
	movq	(FRAME_SP - FRAME_TRAPNO)(%rsp), %rsp
	swapgs
	sysretq

1:	pop_regs
	addq	$16, %rsp
	swapgs
	iretq

	.section .note.GNU-stack, "", @progbits
