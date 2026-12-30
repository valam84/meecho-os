#ifndef _X86_64_ACONST_H
#define _X86_64_ACONST_H

#include <machine/interrupt.h>
#include <machine/memory.h>
#include <machine/vm.h>

/*
 * Selectors.  The order is dictated by SYSCALL and SYSRET, which compute all
 * four from the two bases in the STAR register: the kernel's stack segment
 * is its code segment plus 8, the user's stack segment is the base plus 8
 * and the user's 64-bit code segment the base plus 16.
 */
#define KERN_CS_SELECTOR	0x08
#define KERN_DS_SELECTOR	0x10
#define USER_BASE_SELECTOR	0x1b	/* what STAR holds; not a segment */
#define USER_DS_SELECTOR	0x23
#define USER_CS_SELECTOR	0x2b
#define TSS_SELECTOR		0x30
#define GDT_SIZE		8	/* entries; the TSS takes two */

/* RFLAGS */
#define PSW_C			0x00000001UL
#define PSW_MBO			0x00000002UL	/* must be one */
#define PSW_TF			0x00000100UL
#define PSW_IF			0x00000200UL
#define PSW_DF			0x00000400UL
#define PSW_IOPL		0x00003000UL
#define PSW_NT			0x00004000UL
#define PSW_RF			0x00010000UL
#define PSW_AC			0x00040000UL

/*
 * What a process may set for itself through sigreturn or ptrace: carry,
 * parity, auxiliary, zero, sign, direction, overflow, alignment check, ID.
 * Not TF, which MF_STEP owns, and above all not IF and IOPL.
 */
#define PSW_USER		0x00240cd5UL

#define INIT_PSW		(PSW_MBO | PSW_IF)
#define INIT_TASK_PSW		PSW_MBO

#define SET_USR_PSW(rp, npsw)						\
	((rp)->p_reg.psw = ((rp)->p_reg.psw & ~PSW_USER) |		\
	    ((npsw) & PSW_USER))

/* What SYSCALL clears in RFLAGS on the way in. */
#define SYSCALL_FLAG_MASK						\
	(PSW_TF | PSW_IF | PSW_DF | PSW_IOPL | PSW_NT | PSW_RF | PSW_AC)

/* Trap numbers.  0-31 are the processor's, 0x30 and up the interrupts'. */
#define VEC_DIVIDE		0
#define VEC_DEBUG		1
#define VEC_NMI			2
#define VEC_BREAKPOINT		3
#define VEC_OVERFLOW		4
#define VEC_BOUNDS		5
#define VEC_INVAL_OP		6
#define VEC_NO_FPU		7
#define VEC_DOUBLE_FAULT	8
#define VEC_INVAL_TSS		10
#define VEC_SEG_NOT_PRES	11
#define VEC_STACK_FAULT		12
#define VEC_PROTECTION		13
#define VEC_PAGE_FAULT		14
#define VEC_FPU			16
#define VEC_ALIGNMENT		17
#define VEC_MACHINE_CHECK	18
#define VEC_SIMD		19

/* Not a vector: how the SYSCALL path fills trapno, so that the way out knows
 * SYSRET will do.  Anything that rewrites a frame wholesale clears it. */
#define TRAP_SYSCALL		0x100

/* Interrupt stacks: where the processor goes for the three exceptions that
 * can arrive when the current stack cannot be trusted. */
#define IST_NMI			1
#define IST_DOUBLE_FAULT	2
#define IST_MACHINE_CHECK	3
#define NR_IST			3

/*
 * Kernel stacks: two pages, with an unmapped guard of the same size below.
 * A page fault on the guard cannot push its frame and becomes a double
 * fault, which has a stack of its own and names the overflow.
 */
#define K_STACK_SHIFT		(AMD64_PAGE_SHIFT + 1)
#define K_STACK_SIZE		(1 << K_STACK_SHIFT)

/* MSRs */
#define MSR_EFER		0xc0000080
#define EFER_SCE		0x001
#define EFER_LME		0x100
#define EFER_NXE		0x800
#define MSR_STAR		0xc0000081
#define MSR_LSTAR		0xc0000082
#define MSR_CSTAR		0xc0000083
#define MSR_SFMASK		0xc0000084
#define MSR_PAT			0x277
#define MSR_FS_BASE		0xc0000100
#define MSR_GS_BASE		0xc0000101
#define MSR_KERNEL_GS_BASE	0xc0000102

/* First address that is not a process's to use. */
#define USER_VA_END		0x0000800000000000UL

/* struct cpu_area, for assembly; checked in protect.c. */
#define CPU_KSTACK		8
#define CPU_FRAME_END		16
#define CPU_USER_SP		24
#define CPU_TSS			32
#define CPU_CPU			40
#define TSS_RSP0		4

/* struct stackframe_s, for assembly; checked in trap.c. */
#define FRAME_SIZE		176
#define FRAME_TRAPNO		120
#define FRAME_PC		136
#define FRAME_CS		144
#define FRAME_PSW		152
#define FRAME_SP		160

#define PG_ALLOCATEME ((phys_bytes)-1)

#endif /* _X86_64_ACONST_H */
