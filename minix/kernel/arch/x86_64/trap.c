/*
 * What the kernel does with a trap once vectors.S has built a frame.
 *
 * A trap from user mode never returns from here: it leaves through
 * switch_to_user(), to whatever process should run next.  A trap from the
 * kernel is one of three things: the interrupt that ends a halt in idle(), a
 * bad pointer met by one of the two message copies, or the end.
 */

#include "kernel/kernel.h"
#include "kernel/proc.h"
#include "kernel/proto.h"
#include "kernel/interrupt.h"

#include <assert.h>
#include <signal.h>
#include <stddef.h>
#include <string.h>

#include <minix/com.h>
#include <machine/vm.h>
#include <machine/interrupt.h>
#include <machine/ipcconst.h>

#include "archconst.h"
#include "arch_proto.h"
#include "direct_utils.h"
#include "kernel/debug.h"
#include "kernel/ktrace.h"

#define NR_EXCEPTIONS	32

/* What the assembly believes. */
typedef int _trap_frame_offsets_check[
	(offsetof(struct stackframe_s, trapno) == FRAME_TRAPNO &&
	 offsetof(struct stackframe_s, pc) == FRAME_PC &&
	 offsetof(struct stackframe_s, cs) == FRAME_CS &&
	 offsetof(struct stackframe_s, psw) == FRAME_PSW &&
	 offsetof(struct stackframe_s, sp) == FRAME_SP &&
	 sizeof(struct stackframe_s) == FRAME_SIZE) ? 1 : -1];

/* A process is found through its p_reg, and the processor aligns the end of
 * p_reg down to 16 before it writes there. */
typedef int _trap_proc_shape_check[
	(offsetof(struct proc, p_reg) == 0 &&
	 sizeof(struct proc) % 16 == 0 && FRAME_SIZE % 16 == 0) ? 1 : -1];

static const struct {
	const char *name;
	int signum;
} exceptions[NR_EXCEPTIONS] = {
	[VEC_DIVIDE] = { "divide error", SIGFPE },
	[VEC_DEBUG] = { "debug", SIGTRAP },
	[VEC_NMI] = { "NMI", 0 },
	[VEC_BREAKPOINT] = { "breakpoint", SIGTRAP },
	[VEC_OVERFLOW] = { "overflow", SIGFPE },
	[VEC_BOUNDS] = { "bounds", SIGFPE },
	[VEC_INVAL_OP] = { "invalid opcode", SIGILL },
	[VEC_NO_FPU] = { "no FPU", SIGFPE },
	[VEC_DOUBLE_FAULT] = { "double fault", 0 },
	[VEC_INVAL_TSS] = { "invalid TSS", SIGBUS },
	[VEC_SEG_NOT_PRES] = { "segment not present", SIGBUS },
	[VEC_STACK_FAULT] = { "stack fault", SIGSEGV },
	[VEC_PROTECTION] = { "general protection", SIGSEGV },
	[VEC_PAGE_FAULT] = { "page fault", SIGSEGV },
	[VEC_FPU] = { "x87 error", SIGFPE },
	[VEC_ALIGNMENT] = { "alignment check", SIGBUS },
	[VEC_MACHINE_CHECK] = { "machine check", 0 },
	[VEC_SIMD] = { "SIMD error", SIGFPE },
};

/*===========================================================================*
 *				inkernel_disaster			     *
 *===========================================================================*/
static void __dead
inkernel_disaster(struct stackframe_s *frame)
{
	struct proc *saved = get_cpulocal_var(proc_ptr);
	const char *name = frame->trapno < NR_EXCEPTIONS ?
	    exceptions[frame->trapno].name : NULL;

	printf("\nkernel exception %lu (%s), error 0x%lx, cr2 0x%lx\n",
	    frame->trapno, name != NULL ? name : "unexpected", frame->err,
	    read_cr2());
	printf("pc 0x%lx sp 0x%lx fp 0x%lx psw 0x%lx cr3 0x%lx\n", frame->pc,
	    frame->sp, frame->fp, frame->psw, read_cr3());
	printf("ax %lx bx %lx cx %lx dx %lx si %lx di %lx\n", frame->retreg,
	    frame->bx, frame->cx, frame->dx, frame->si, frame->di);
	printf("kernel stack: ");
	kernel_stacktrace(frame->fp);

	if (saved != NULL)
		proc_stacktrace(saved);

	panic("exception in the kernel");
}

/*===========================================================================*
 *				pagefault				     *
 *===========================================================================*/
static void
pagefault(struct proc *pr, struct stackframe_s *frame, vir_bytes addr)
{
	message m_pagefault;
	int err;

	/* VM resolves page faults; its own nobody can. */
	if (pr->p_endpoint == VM_PROC_NR) {
		printf("pagefault for VM, pc 0x%lx sp 0x%lx addr 0x%lx "
		    "error 0x%lx\n", frame->pc, frame->sp, addr, frame->err);
		proc_stacktrace(pr);
		panic("pagefault in VM");
	}

	STOPRACE_CHECK(pr, "page fault", (int)frame->err);

	/* Do not schedule this process until the fault has been handled. */
	RTS_SET(pr, RTS_PAGEFAULT);

	/* The flags are the processor's error code, which VM decodes with
	 * the PFERR_* macros of its own arch directory. */
	m_pagefault.m_source = pr->p_endpoint;
	m_pagefault.m_type = VM_PAGEFAULT;
	m_pagefault.VPF_ADDR = addr;
	m_pagefault.VPF_FLAGS = (int)frame->err;

	if ((err = mini_send(pr, VM_PROC_NR, &m_pagefault, FROM_KERNEL)))
		panic("pagefault: mini_send returned %d", err);
}

/*===========================================================================*
 *				do_syscall				     *
 *===========================================================================*/
static void
do_syscall(struct proc *pr)
{
	switch (pr->p_reg.retreg) {
	case KERVEC_INTR:
		kernel_call((message *)pr->p_reg.di, pr);
		break;

	case SETFSBASE_INTR:
		if (pr->p_reg.di >= USER_VA_END) {
			pr->p_reg.retreg = (reg_t)EINVAL;
			break;
		}
		set_fsbase(pr, pr->p_reg.di);
		pr->p_reg.retreg = OK;
		break;

	case SETGSBASE_INTR:
		/* Not in the upper half, whatever the processor would allow:
		 * trap_paranoid tells the kernel's GS from a process's by the
		 * half it is in. */
		if (pr->p_reg.di >= USER_VA_END) {
			pr->p_reg.retreg = (reg_t)EINVAL;
			break;
		}
		set_gsbase(pr, pr->p_reg.di);
		pr->p_reg.retreg = OK;
		break;

	case GETGSBASE_INTR:
		pr->p_reg.retreg = rdmsr(MSR_KERNEL_GS_BASE);
		break;

	default:
		/* An IPC call, or a number do_ipc() will turn down. */
		arch_do_syscall(pr);
		break;
	}
}

#if KTRACE
static unsigned
ktrace_entry_class(const struct stackframe_s *frame)
{
	switch (frame->trapno) {
	case TRAP_SYSCALL:
		if (frame->retreg == KERVEC_INTR)
			return KTE_KCALL;
		if (frame->retreg == SETFSBASE_INTR ||
		    frame->retreg == SETGSBASE_INTR ||
		    frame->retreg == GETGSBASE_INTR)
			return KTE_OTHER;
		return KTE_IPC;
	case VEC_PAGE_FAULT:
		return KTE_FAULT;
	case VEC_NO_FPU:
		return KTE_FPU;
	default:
		return frame->trapno >= IRQ0_VECTOR ? KTE_IRQ_USER : KTE_OTHER;
	}
}
#endif

static int
is_irq(u64_t trapno)
{
	return trapno >= IRQ0_VECTOR && trapno < IRQ0_VECTOR + NR_IRQ_VECTORS;
}

/*
 * What a CPU hears from its own local APIC and from the other CPUs.  Told
 * that it is over first: these are edges, and nothing is waiting to be
 * silenced.
 */
static int
local_interrupt(u64_t trapno)
{
	switch (trapno) {
	case SPURIOUS_VECTOR:
		return 1;		/* not to be acknowledged */
#ifdef CONFIG_SMP
	case TIMER_VECTOR:
		lapic_ack();
		ap_timer_int_handler();
		return 1;
	case IPI_SCHED_VECTOR:
		lapic_ack();
		smp_ipi_sched_handler();
		return 1;
	case IPI_HALT_VECTOR:
		lapic_ack();
		smp_ipi_halt_handler();
		return 1;
#endif
	}
	return 0;
}

/*===========================================================================*
 *				trap_handler				     *
 *===========================================================================*/
/* From user mode. */
void
trap_handler(struct stackframe_s *frame)
{
	struct proc *pr = get_cpulocal_var(proc_ptr);
	unsigned trapno = (unsigned)frame->trapno;
	vir_bytes cr2 = 0;

	/* Before anything can fault and replace it. */
	if (trapno == VEC_PAGE_FAULT)
		cr2 = read_cr2();

	/* The frame is the process's own p_reg. */
	assert((struct proc *)frame == pr);
	assert(!iskernelp(pr));

	/* Stop charging the process and start charging the kernel. */
	context_stop(pr);
	KTRACE_ENTER(ktrace_entry_class(frame));

	if (is_irq(trapno)) {
		pic_dispatch(trapno - IRQ0_VECTOR);
		return;
	}
	if (local_interrupt(trapno))
		return;

	/*
	 * A process stopped by another CPU while it was on its way in here
	 * must not have its request served: whoever stopped it counts on it
	 * asking nothing.  Its trap is undone and taken again when it runs
	 * next; SYSCALL is two bytes long and has changed nothing but rcx
	 * and r11.  See trap_handler() of the aarch64 port.
	 */
	if (!proc_is_runnable(pr)) {
		if (trapno == TRAP_SYSCALL)
			pr->p_reg.pc -= 2;
		STOPRACE_UNDONE(pr, "trap", (int)trapno);
		return;
	}

	switch (trapno) {
	case TRAP_SYSCALL:
		do_syscall(pr);
		break;

	case VEC_PAGE_FAULT:
		pagefault(pr, frame, cr2);
		break;

	case VEC_NO_FPU:
		copr_not_available_handler();
		break;

	default:
		if (trapno >= NR_EXCEPTIONS ||
		    exceptions[trapno].signum == 0) {
			printf("KERNEL: unexpected trap %u by %s / %d, "
			    "pc 0x%lx\n", trapno, pr->p_name, pr->p_endpoint,
			    frame->pc);
			cause_sig(proc_nr(pr), SIGILL);
			break;
		}
		cause_sig(proc_nr(pr), exceptions[trapno].signum);
		break;
	}
}

/*===========================================================================*
 *				trap_handler_kernel			     *
 *===========================================================================*/
/* From the kernel.  Nonzero: do not resume, pick a process. */
int
trap_handler_kernel(struct stackframe_s *frame)
{
	if (is_irq(frame->trapno)) {
		/* Interrupts are only ever on in halt_cpu(). */
		context_stop_idle();
		KTRACE_ENTER(KTE_IRQ_IDLE);
		pic_dispatch(frame->trapno - IRQ0_VECTOR);
		return 1;
	}
	if (frame->trapno >= TIMER_VECTOR && frame->trapno <= SPURIOUS_VECTOR) {
		context_stop_idle();
		KTRACE_ENTER(KTE_IRQ_IDLE);
		(void)local_interrupt(frame->trapno);
		return 1;
	}

	/* A process gave a bad pointer to a message; it gets an error. */
	if (frame->trapno == VEC_PAGE_FAULT &&
	    ((frame->pc >= (reg_t)copy_msg_to_user &&
	      frame->pc < (reg_t)__copy_msg_to_user_end) ||
	     (frame->pc >= (reg_t)copy_msg_from_user &&
	      frame->pc < (reg_t)__copy_msg_from_user_end))) {
		frame->pc = (reg_t)__user_copy_msg_pointer_failure;
		return 0;
	}

	inkernel_disaster(frame);
}

/*===========================================================================*
 *				trap_handler_paranoid			     *
 *===========================================================================*/
/* NMI, double fault and machine check: on their own stacks, from anywhere. */
void
trap_handler_paranoid(struct stackframe_s *frame)
{
	vir_bytes guard, cr2;

	switch (frame->trapno) {
	case VEC_NMI:
		/* The machine saying something is wrong without saying
		 * what: memory parity, a bus error, a button. */
		printf("KERNEL: NMI at pc 0x%lx, port 0x61 reads 0x%x\n",
		    frame->pc, inb(0x61));
		return;

	case VEC_DOUBLE_FAULT:
		cr2 = read_cr2();
		guard = (vir_bytes)get_k_stack_top(cpuid) - 2 * K_STACK_SIZE;
		if (cr2 >= guard && cr2 < guard + K_STACK_SIZE) {
			printf("\ncpu %u: kernel stack overflow: sp 0x%lx, "
			    "the stack ends at 0x%lx\n", cpuid, frame->sp,
			    guard + K_STACK_SIZE);
		}
		inkernel_disaster(frame);

	default:
		inkernel_disaster(frame);
	}
}
