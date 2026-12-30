/*
 * What the kernel can say about where it, or a process, was.
 */

#include "kernel/kernel.h"
#include "kernel/proc.h"
#include "kernel/proto.h"

#include <assert.h>
#include <stdlib.h>
#include <machine/vm.h>

#include "archconst.h"
#include "arch_proto.h"

#if USE_SYSDEBUG

/* How far back to walk before giving up on a damaged or hostile chain. */
#define STACKTRACE_MAX_FRAMES	16

/*===========================================================================*
 *				read_frame				     *
 *===========================================================================*/
/*
 * One stack frame of a process: the caller's frame pointer and the return
 * address, at [rbp] and [rbp + 8].
 *
 * Read through data_copy() rather than dereferenced. The addresses come out
 * of a stack that may well be the reason the kernel is printing a trace at
 * all, so every one of them is a pointer that has to be allowed to be wrong -
 * and data_copy() walks the process's own page tables to check, which is
 * exactly the question being asked. A trace that panicked would be worse than
 * no trace.
 */
static int
read_frame(struct proc *pr, reg_t fp, reg_t *next_fp, reg_t *ret_addr)
{
	reg_t frame[2];

	if (fp == 0 || (fp % sizeof(reg_t)) != 0)
		return 0;

	if (data_copy(pr->p_endpoint, fp, KERNEL, (vir_bytes)frame,
	    sizeof(frame)) != OK)
		return 0;

	*next_fp = frame[0];
	*ret_addr = frame[1];

	return 1;
}

/*===========================================================================*
 *				proc_stacktrace				     *
 *===========================================================================*/
void
proc_stacktrace(struct proc *whichproc)
{
	reg_t fp = whichproc->p_reg.fp;
	reg_t next_fp, ret_addr;
	int i;

	printf("%-8.8s %6d pc 0x%lx sp 0x%lx ", whichproc->p_name,
	    whichproc->p_endpoint, (unsigned long)whichproc->p_reg.pc,
	    (unsigned long)whichproc->p_reg.sp);

	/* Code built without frame pointers has no chain to follow; then
	 * the program counter is all there is. */
	for (i = 0; i < STACKTRACE_MAX_FRAMES; i++) {
		if (!read_frame(whichproc, fp, &next_fp, &ret_addr))
			break;

		printf("0x%lx ", (unsigned long)ret_addr);

		/*
		 * The chain must go towards higher addresses, or it is not a
		 * chain: a frame pointing at itself or backwards is a corrupt
		 * stack, and following it is how a trace becomes a hang.
		 */
		if (next_fp <= fp)
			break;

		fp = next_fp;
	}

	printf("\n");
}

/*===========================================================================*
 *				kernel_stack_bounds			     *
 *===========================================================================*/
/*
 * The stack an address lies on, as [lo, hi).  The kernel's own chain is read
 * as it stands, so this is what keeps the walk from wandering: every record
 * has to lie on the stack the walk started on.
 */
static int
kernel_stack_bounds(vir_bytes a, vir_bytes *lo, vir_bytes *hi)
{
	if (a >= (vir_bytes)k_stacks_start && a < (vir_bytes)k_stacks_end) {
		*lo = (a & ~(vir_bytes)(2 * K_STACK_SIZE - 1)) + K_STACK_SIZE;
		*hi = *lo + K_STACK_SIZE;
	} else if (a >= (vir_bytes)ist_stacks &&
	    a < (vir_bytes)ist_stacks + sizeof(ist_stacks)) {
		*lo = a & ~(vir_bytes)(K_STACK_SIZE - 1);
		*hi = *lo + K_STACK_SIZE;
	} else if (a >= (vir_bytes)boot_stack && a < (vir_bytes)boot_stack_top) {
		*lo = (vir_bytes)boot_stack;
		*hi = (vir_bytes)boot_stack_top;
	} else
		return 0;

	return a >= *lo;
}

/*===========================================================================*
 *				kernel_stacktrace			     *
 *===========================================================================*/
/* Return addresses, innermost first, starting at a frame record. */
void
kernel_stacktrace(vir_bytes fp)
{
	vir_bytes lo, hi, next;
	int i;

	if (!kernel_stack_bounds(fp, &lo, &hi)) {
		printf("(fp 0x%lx is on no kernel stack)\n", (unsigned long)fp);
		return;
	}

	for (i = 0; i < 2 * STACKTRACE_MAX_FRAMES; i++) {
		if (fp < lo || fp + 2 * sizeof(reg_t) > hi ||
		    (fp % sizeof(reg_t)) != 0)
			break;

		next = ((vir_bytes *)fp)[0];
		printf("0x%lx ", (unsigned long)((reg_t *)fp)[1]);

		if (next <= fp)
			break;
		fp = next;
	}

	printf("\n");
}

/* The kernel's version of the libsys one, which panic() calls. */
void
util_stacktrace(void)
{
	kernel_stacktrace((vir_bytes)__builtin_frame_address(0));
}

#else /* !USE_SYSDEBUG */

void
proc_stacktrace(struct proc *whichproc)
{
}

void
kernel_stacktrace(vir_bytes fp)
{
}

void
util_stacktrace(void)
{
}

#endif /* USE_SYSDEBUG */
