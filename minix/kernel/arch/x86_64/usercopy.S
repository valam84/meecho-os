/*
 * Moving a message between a process and the kernel.
 *
 * The one place where the kernel uses a process's pointer as it comes, with
 * the process's page table loaded.  The access may fault, and that is
 * expected: the page fault handler recognises the span of these routines by
 * the instruction pointer and resumes at __user_copy_msg_pointer_failure,
 * which returns -1.  Everything else resolves addresses through the page
 * tables first; see memory.c.
 *
 * The page tables do not stop the kernel from reading its own memory, so the
 * range is checked here: a pointer into the upper half is a bad pointer.
 */

#include <minix/ipcconst.h>
#include "archconst.h"

#if M_MESSAGE_SIZE != 128
#error "the unrolled message copy below is written for a 128-byte message"
#endif

	.macro	copy64 o
	movq	(\o + 0)(%rdi), %rax
	movq	(\o + 8)(%rdi), %rcx
	movq	(\o + 16)(%rdi), %rdx
	movq	(\o + 24)(%rdi), %r8
	movq	%rax, (\o + 0)(%rsi)
	movq	%rcx, (\o + 8)(%rsi)
	movq	%rdx, (\o + 16)(%rsi)
	movq	%r8, (\o + 24)(%rsi)
	movq	(\o + 32)(%rdi), %rax
	movq	(\o + 40)(%rdi), %rcx
	movq	(\o + 48)(%rdi), %rdx
	movq	(\o + 56)(%rdi), %r8
	movq	%rax, (\o + 32)(%rsi)
	movq	%rcx, (\o + 40)(%rsi)
	movq	%rdx, (\o + 48)(%rsi)
	movq	%r8, (\o + 56)(%rsi)
	.endm

	.macro	user_copy user
	movabsq	$(USER_VA_END - M_MESSAGE_SIZE), %rax
	cmpq	%rax, \user
	ja	__user_copy_msg_pointer_failure
	cmpl	$0, cpu_smap(%rip)
	je	1f
	stac
	copy64	0
	copy64	64
	clac
	xorl	%eax, %eax
	ret
1:	copy64	0
	copy64	64
	.endm

	.text

/* int copy_msg_from_user(message *user_mbuf, message *dst) */
	.balign	16
	.globl	copy_msg_from_user, __copy_msg_from_user_end
copy_msg_from_user:
	user_copy %rdi
__copy_msg_from_user_end:
	xorl	%eax, %eax
	ret

/* int copy_msg_to_user(message *src, message *user_mbuf) */
	.balign	16
	.globl	copy_msg_to_user, __copy_msg_to_user_end
copy_msg_to_user:
	user_copy %rsi
__copy_msg_to_user_end:
	xorl	%eax, %eax
	ret

	.globl	__user_copy_msg_pointer_failure
__user_copy_msg_pointer_failure:
	cmpl	$0, cpu_smap(%rip)
	je	1f
	clac
1:	movl	$-1, %eax
	ret

	.section .note.GNU-stack, "", @progbits
