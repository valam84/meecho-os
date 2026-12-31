/*
 * Where the boot loader enters the kernel, and the way from there to C.
 *
 * Both Multiboot protocols hand the machine over in 32-bit protected mode
 * with paging off, a magic number in eax and the physical address of their
 * information block in ebx.  From that to a 64-bit kernel in the upper half
 * is one page of code: build a map of the first 4 GiB, turn paging and long
 * mode on, and jump.  The map covers the same memory twice, at its physical
 * address and at KERNEL_VA_OFFSET above it; the first copy is what keeps
 * these instructions fetchable across the switch, and pg_mapkernel() does
 * not repeat it in the tables the kernel goes on to use.
 */

#include <machine/multiboot.h>
#include <machine/vm.h>
#include "archconst.h"

#ifndef CONFIG_MAX_CPUS
#define CONFIG_MAX_CPUS	1	/* as in kernel.h */
#endif

#define PHYS(sym)	((sym) - KERNEL_VA_OFFSET)
#define PG_PW		3	/* present, writable */

	.section .text.head, "ax"
	.code32

/*
 * Multiboot 1, for QEMU's -kernel.  With the address fields filled in the
 * loader copies the file as it is and never looks for an ELF header.
 */
	.balign	8
mb1_header:
	.long	MB1_HEADER_MAGIC
#define MB1_FLAGS \
	(MB1_HEADER_PAGE_ALIGN | MB1_HEADER_MEMORY_INFO | MB1_HEADER_ADDRESSES)
	.long	MB1_FLAGS
	.long	-(MB1_HEADER_MAGIC + MB1_FLAGS)
	.long	PHYS(mb1_header)
	.long	PHYS(__kernel_start)
	.long	PHYS(_edata)
	.long	PHYS(__bss_end)
	.long	PHYS(_start)

/* Multiboot 2, for GRUB, on BIOS and UEFI machines alike. */
	.balign	8
mb2_header:
	.long	MB2_HEADER_MAGIC
	.long	0				/* i386 protected mode */
	.long	mb2_header_end - mb2_header
	.long	-(MB2_HEADER_MAGIC + (mb2_header_end - mb2_header))
	/* a framebuffer, if there is one; the size is the loader's choice */
	.short	5, 1
	.long	20
	.long	0, 0, 32
	.balign	8
	/* modules on page boundaries */
	.short	6, 0
	.long	8
	/* the end */
	.short	0, 0
	.long	8
mb2_header_end:

	.globl	_start
	.type	_start, @function
_start:
	cli
	cld
	movl	%eax, %ebp			/* the magic */
	movl	%ebx, %esi			/* the information block */

	/* The loader clears .bss by its own account; this costs little. */
	movl	$PHYS(__bss_start), %edi
	movl	$PHYS(__bss_end), %ecx
	subl	%edi, %ecx
	shrl	$2, %ecx
	xorl	%eax, %eax
	rep stosl

	movl	$PHYS(boot_stack_top), %esp

	/* Is there a long mode to go to? */
	movl	$0x80000000, %eax
	cpuid
	cmpl	$0x80000001, %eax
	jb	no_long_mode
	movl	$0x80000001, %eax
	cpuid
	btl	$29, %edx
	jnc	no_long_mode
	movl	%edx, %edi			/* bit 20: NX */

	/* 2 MiB pages over the first 4 GiB: four page directories. */
	movl	$PHYS(boot_pd), %ebx
	movl	$(PG_PW | 0x80), %eax	/* PS */
	xorl	%ecx, %ecx
1:	movl	%eax, (%ebx, %ecx, 8)
	addl	$0x200000, %eax
	incl	%ecx
	cmpl	$(4 * 512), %ecx
	jne	1b

	movl	$(PHYS(boot_pd) + PG_PW), %eax
	movl	$PHYS(boot_pdpt), %ebx
	xorl	%ecx, %ecx
2:	movl	%eax, (%ebx, %ecx, 8)
	addl	$4096, %eax
	incl	%ecx
	cmpl	$4, %ecx
	jne	2b

	movl	$(PHYS(boot_pdpt) + PG_PW), %eax
	movl	%eax, PHYS(boot_pml4)
	movl	%eax, PHYS(boot_pml4) + 256 * 8

	movl	%cr4, %eax
	orl	$AMD64_CR4_PAE, %eax
	movl	%eax, %cr4
	movl	$PHYS(boot_pml4), %eax
	movl	%eax, %cr3

	movl	$MSR_EFER, %ecx
	rdmsr
	orl	$(EFER_LME | EFER_SCE), %eax
	btl	$20, %edi
	jnc	3f
	orl	$EFER_NXE, %eax
3:	wrmsr

	movl	%cr0, %eax
	andl	$~(AMD64_CR0_EM | AMD64_CR0_TS), %eax
	orl	$(AMD64_CR0_PG | AMD64_CR0_WP | AMD64_CR0_NE | AMD64_CR0_MP), %eax
	movl	%eax, %cr0

	lgdt	PHYS(boot_gdt_ptr)
	ljmp	$KERN_CS_SELECTOR, $PHYS(start64)

no_long_mode:
	/* No console yet but the one every PC of that age has. */
	movl	$PHYS(no_long_mode_text), %esi
	movl	$0xb8000, %edi
	movb	$0x4f, %ah
4:	lodsb
	testb	%al, %al
	jz	5f
	stosw
	jmp	4b
5:	hlt
	jmp	5b

	.code64
start64:
	movabsq	$start_high, %rax
	jmp	*%rax
start_high:
	xorl	%eax, %eax
	movl	%eax, %ds
	movl	%eax, %es
	movl	%eax, %fs
	movl	%eax, %gs
	movl	%eax, %ss
	leaq	boot_stack_top(%rip), %rsp
	movl	%ebp, %edi
	movl	%esi, %esi			/* zero-extended */
	xorl	%ebp, %ebp			/* the end of the frame chain */
	call	pre_init
	ud2
	.size	_start, . - _start

#ifdef CONFIG_SMP
/*
 * The other CPUs.  Each is started in real mode at a page below 1 MB, where
 * arch_smp.c has put a copy of the few instructions up to ap_start16_end, and
 * goes the same way as the first one, over the same tables.
 */
	.code16
	.globl	ap_start16, ap_start16_end
ap_start16:
	cli
	cld
	movw	%cs, %ax
	movw	%ax, %ds
	lgdtl	ap_gdt_ptr - ap_start16
	movl	%cr0, %eax
	orl	$AMD64_CR0_PE, %eax
	movl	%eax, %cr0
	ljmpl	$0x18, $PHYS(ap_start32)
	.balign	8
ap_gdt_ptr:
	.short	boot_gdt_ptr - boot_gdt - 1
	.long	PHYS(boot_gdt)
ap_start16_end:

	.code32
ap_start32:
	movl	$KERN_DS_SELECTOR, %eax
	movl	%eax, %ds
	movl	%eax, %es
	movl	%eax, %ss

	/* The first CPU's EFER and CR4, as they were at this point. */
	movl	%cr4, %eax
	orl	$AMD64_CR4_PAE, %eax
	movl	%eax, %cr4
	movl	$PHYS(boot_pml4), %eax
	movl	%eax, %cr3

	movl	$0x80000001, %eax
	cpuid
	movl	%edx, %edi
	movl	$MSR_EFER, %ecx
	rdmsr
	orl	$(EFER_LME | EFER_SCE), %eax
	btl	$20, %edi
	jnc	1f
	orl	$EFER_NXE, %eax
1:	wrmsr

	/* A CPU comes out of INIT with its caches off. */
	movl	%cr0, %eax
	andl	$~(AMD64_CR0_EM | AMD64_CR0_TS | AMD64_CR0_CD | AMD64_CR0_NW), %eax
	orl	$(AMD64_CR0_PG | AMD64_CR0_WP | AMD64_CR0_NE | AMD64_CR0_MP), %eax
	movl	%eax, %cr0
	ljmp	$KERN_CS_SELECTOR, $PHYS(ap_start64)

	.code64
ap_start64:
	movabsq	$ap_start_high, %rax
	jmp	*%rax
ap_start_high:
	xorl	%eax, %eax
	movl	%eax, %ds
	movl	%eax, %es
	movl	%eax, %fs
	movl	%eax, %gs
	movl	%eax, %ss

	/* Which CPU am I?  One number is on offer at a time; a CPU that wakes
	 * up after it was given up on finds none, and stays here. */
	movl	$-1, %edi
	xchgl	%edi, ap_claim(%rip)
	testl	%edi, %edi
	jns	3f
2:	cli
	hlt
	jmp	2b

	/* k_stacks_start + 2 * (cpu + 1) * K_STACK_SIZE */
3:	leal	1(%rdi), %eax
	shlq	$(K_STACK_SHIFT + 1), %rax
	leaq	k_stacks_start(%rip), %rsp
	addq	%rax, %rsp
	xorl	%ebp, %ebp
	call	smp_ap_boot
	ud2
#endif

no_long_mode_text:
	.asciz	"MEECHO needs a 64-bit processor."

	.balign	8
boot_gdt:
	.quad	0
	.quad	0x00af9b000000ffff		/* 0x08: 64-bit code */
	.quad	0x00cf93000000ffff		/* 0x10: data */
	.quad	0x00cf9b000000ffff		/* 0x18: 32-bit code */
boot_gdt_ptr:
	.short	boot_gdt_ptr - boot_gdt - 1
	.long	PHYS(boot_gdt)

	.section .bss
	.balign	4096
boot_pml4:	.skip	4096
boot_pdpt:	.skip	4096
boot_pd:	.skip	4 * 4096

	.balign	16
	.globl	boot_stack, boot_stack_top
boot_stack:	.skip	16384
boot_stack_top:

/*
 * The kernel stacks, a guard and a stack per CPU.  pg_mapkernel() leaves the
 * guards out of the map.
 */
	.balign	2 * K_STACK_SIZE
	.globl	k_stacks_start, k_stacks_end
k_stacks_start:	.skip	2 * K_STACK_SIZE * CONFIG_MAX_CPUS
k_stacks_end:

	.section .note.GNU-stack, "", @progbits
