/* I/O ports and the interrupt flag, with the names <minix/portio.h> gives. */

	.text
	.globl	inb, inw, inl, outb, outw, outl
	.globl	intr_enable, intr_disable, interrupts_enable, interrupts_disable
	.globl	arch_pause

inb:	movl	%edi, %edx
	xorl	%eax, %eax
	inb	%dx, %al
	ret
inw:	movl	%edi, %edx
	xorl	%eax, %eax
	inw	%dx, %ax
	ret
inl:	movl	%edi, %edx
	inl	%dx, %eax
	ret
outb:	movl	%edi, %edx
	movl	%esi, %eax
	outb	%al, %dx
	ret
outw:	movl	%edi, %edx
	movl	%esi, %eax
	outw	%ax, %dx
	ret
outl:	movl	%edi, %edx
	movl	%esi, %eax
	outl	%eax, %dx
	ret

intr_enable:
interrupts_enable:
	sti
	ret
intr_disable:
interrupts_disable:
	cli
	ret
arch_pause:
	pause
	ret

	.section .note.GNU-stack, "", @progbits
