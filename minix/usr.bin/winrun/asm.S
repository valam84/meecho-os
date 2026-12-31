/* Things C cannot say. */
	.text

/* u64 call_on_stack(void *entry (Windows ABI), void *argument, void *top) */
	.globl	call_on_stack
	.type	call_on_stack, @function
call_on_stack:
	pushq	%rbp
	movq	%rsp, %rbp
	movq	%rdx, %rsp
	andq	$-16, %rsp
	subq	$32, %rsp	/* the callee's home for its four registers */
	movq	%rsi, %rcx
	xorl	%edx, %edx
	call	*%rdi
	movq	%rbp, %rsp
	popq	%rbp
	ret
	.size	call_on_stack, . - call_on_stack

/*
 * int _setjmp(jmp_buf, void *frame), void longjmp(jmp_buf, int), Windows ABI.
 * The layout is _JUMP_BUFFER's.  longjmp goes straight to its target: it does
 * not run the __finally blocks on the way.
 */
	.globl	w_setjmp
	.type	w_setjmp, @function
w_setjmp:
	movq	%rdx, 0x00(%rcx)
	movq	%rbx, 0x08(%rcx)
	leaq	8(%rsp), %rax
	movq	%rax, 0x10(%rcx)
	movq	%rbp, 0x18(%rcx)
	movq	%rsi, 0x20(%rcx)
	movq	%rdi, 0x28(%rcx)
	movq	%r12, 0x30(%rcx)
	movq	%r13, 0x38(%rcx)
	movq	%r14, 0x40(%rcx)
	movq	%r15, 0x48(%rcx)
	movq	(%rsp), %rax
	movq	%rax, 0x50(%rcx)
	stmxcsr	0x58(%rcx)
	fnstcw	0x5c(%rcx)
	movups	%xmm6, 0x60(%rcx)
	movups	%xmm7, 0x70(%rcx)
	movups	%xmm8, 0x80(%rcx)
	movups	%xmm9, 0x90(%rcx)
	movups	%xmm10, 0xa0(%rcx)
	movups	%xmm11, 0xb0(%rcx)
	movups	%xmm12, 0xc0(%rcx)
	movups	%xmm13, 0xd0(%rcx)
	movups	%xmm14, 0xe0(%rcx)
	movups	%xmm15, 0xf0(%rcx)
	xorl	%eax, %eax
	ret
	.size	w_setjmp, . - w_setjmp

	.globl	w_longjmp
	.type	w_longjmp, @function
w_longjmp:
	movl	%edx, %eax
	testl	%eax, %eax
	jnz	1f
	incl	%eax
1:	movq	0x08(%rcx), %rbx
	movq	0x18(%rcx), %rbp
	movq	0x20(%rcx), %rsi
	movq	0x28(%rcx), %rdi
	movq	0x30(%rcx), %r12
	movq	0x38(%rcx), %r13
	movq	0x40(%rcx), %r14
	movq	0x48(%rcx), %r15
	ldmxcsr	0x58(%rcx)
	fnclex
	fldcw	0x5c(%rcx)
	movups	0x60(%rcx), %xmm6
	movups	0x70(%rcx), %xmm7
	movups	0x80(%rcx), %xmm8
	movups	0x90(%rcx), %xmm9
	movups	0xa0(%rcx), %xmm10
	movups	0xb0(%rcx), %xmm11
	movups	0xc0(%rcx), %xmm12
	movups	0xd0(%rcx), %xmm13
	movups	0xe0(%rcx), %xmm14
	movups	0xf0(%rcx), %xmm15
	movq	0x50(%rcx), %rdx
	movq	0x10(%rcx), %rsp
	jmp	*%rdx
	.size	w_longjmp, . - w_longjmp

/* Snapshot the caller's AMD64 CONTEXT. The Windows ABI requires
 * the destination to be 16-byte aligned. No unwind is attempted. */
	.globl	RtlCaptureContext
	.type	RtlCaptureContext, @function
RtlCaptureContext:
	movq	%rax, 120(%rcx)
	movq	%rcx, 128(%rcx)
	movq	%rdx, 136(%rcx)
	movq	%rbx, 144(%rcx)
	leaq	8(%rsp), %rax
	movq	%rax, 152(%rcx)
	movq	%rbp, 160(%rcx)
	movq	%rsi, 168(%rcx)
	movq	%rdi, 176(%rcx)
	movq	%r8, 184(%rcx)
	movq	%r9, 192(%rcx)
	movq	%r10, 200(%rcx)
	movq	%r11, 208(%rcx)
	movq	%r12, 216(%rcx)
	movq	%r13, 224(%rcx)
	movq	%r14, 232(%rcx)
	movq	%r15, 240(%rcx)
	movq	(%rsp), %rax
	movq	%rax, 248(%rcx)
	pushfq
	popq	%rax
	movl	%eax, 68(%rcx)
	movw	%cs, 56(%rcx)
	movw	%ds, 58(%rcx)
	movw	%es, 60(%rcx)
	movw	%fs, 62(%rcx)
	movw	%gs, 64(%rcx)
	movw	%ss, 66(%rcx)
	stmxcsr	52(%rcx)
	fxsave64 256(%rcx)
	movl	$0x10000f, 48(%rcx)
	ret
	.size	RtlCaptureContext, . - RtlCaptureContext

	.section .note.GNU-stack, "", @progbits
