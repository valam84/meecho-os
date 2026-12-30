#ifndef _AMD64_STACKFRAME_H
#define _AMD64_STACKFRAME_H

/*
 * The saved register file of a process, which is also, byte for byte, the
 * frame the kernel's entry code builds: TSS.rsp0 points just past p_reg of
 * the running process, so the processor itself pushes ss..pc into it.
 *
 * That puts two demands on the layout.  The last five fields are in the
 * order the processor pushes them, and the size is a multiple of 16, because
 * the processor aligns the stack pointer to 16 before it pushes anything.
 *
 * trapno and err are not part of the process's state; they are here because
 * the processor pushes the error code between pc and whatever comes next.
 */

#ifndef __ASSEMBLER__

#include <stdint.h>

typedef uint64_t reg_t;		/* machine register */

struct stackframe_s {
	reg_t r15;
	reg_t r14;
	reg_t r13;
	reg_t r12;
	reg_t fp;		/* rbp */
	reg_t bx;
	reg_t r11;
	reg_t r10;
	reg_t r9;
	reg_t r8;
	reg_t retreg;		/* rax */
	reg_t cx;
	reg_t dx;
	reg_t si;
	reg_t di;
	reg_t trapno;
	reg_t err;
	reg_t pc;		/* from here on pushed by the processor */
	reg_t cs;
	reg_t psw;
	reg_t sp;
	reg_t ss;
} __attribute__((__aligned__(16)));

#endif /* !__ASSEMBLER__ */

#endif /* _AMD64_STACKFRAME_H */
