/* System dependent functions for use inside the whole kernel. */

#include "kernel/kernel.h"

#include <assert.h>
#include <string.h>
#include <machine/vm.h>
#include <machine/fpu.h>
#include <machine/signal.h>
#include <minix/cpufeature.h>

#include "archconst.h"
#include "arch_proto.h"
#include "direct_utils.h"
#include "kernel/proc.h"
#include "kernel/debug.h"

/*
 * Where each process's FP and SSE registers are kept while another process
 * has the unit.  By slot, because arch_proc_reset() hands them out before
 * there is an allocator and cannot fail.
 */
static struct fpu_state fpu_states[NR_PROCS] __aligned(FPU_ALIGN);

int cpu_smap;
int cpu_nx;

/*
 * Whose FS base is in the processor.  The process can change the register
 * behind the kernel's back - loading a selector into FS replaces the base -
 * so equal values prove nothing across processes: the value is trusted only
 * for the process it was loaded for, and forgotten when its slot changes
 * hands.  The cost of a wrong guess would be one process running with
 * another's thread pointer.
 */
static struct proc *fsbase_owner[CONFIG_MAX_CPUS];
static reg_t fsbase_loaded[CONFIG_MAX_CPUS];

/*
 * The same for the GS base, which waits in MSR_KERNEL_GS_BASE for the SWAPGS
 * on the way out.  Here zero proves something: every base that loading a
 * selector can bring in is zero too (protect.c), so a register that was left
 * at zero is still zero.  Almost all processes are of that kind, and
 * switching between them costs no WRMSR.
 */
static struct proc *gsbase_owner[CONFIG_MAX_CPUS];
static reg_t gsbase_loaded[CONFIG_MAX_CPUS];

/*
 * Forgotten on every CPU: a process that has been on several has left its
 * base in each, and may come back to any.
 */
static void
forget_base(struct proc *owner[], struct proc *p)
{
	int cpu;

	for (cpu = 0; cpu < CONFIG_MAX_CPUS; cpu++)
		if (owner[cpu] == p)
			owner[cpu] = NULL;
}

static void
forget_segbases(struct proc *p)
{
	forget_base(fsbase_owner, p);
	forget_base(gsbase_owner, p);
}

/* SETFSBASE_INTR: a process, or libc on its behalf, sets its TLS pointer. */
void
set_fsbase(struct proc *p, reg_t base)
{
	p->p_seg.p_fsbase = base;

	/* Loading a selector into FS clears the base behind the kernel's back,
	 * so asking for the old value again has to reach the register. */
	forget_base(fsbase_owner, p);
}

/* SETGSBASE_INTR.  Forgotten even if the value is the old one: a process that
 * has loaded a selector asks for the base it had. */
void
set_gsbase(struct proc *p, reg_t base)
{
	p->p_seg.p_gsbase = base;
	forget_base(gsbase_owner, p);
}

/* fork: both bases came with p_seg; the slot is a new process's. */
void
arch_copy_tls(struct proc *dst, const struct proc *src)
{
	assert(dst->p_seg.p_fsbase == src->p_seg.p_fsbase);
	assert(dst->p_seg.p_gsbase == src->p_seg.p_gsbase);
	forget_segbases(dst);
}

/*===========================================================================*
 *				arch_proc_reset				     *
 *===========================================================================*/
void
arch_proc_reset(struct proc *pr)
{
	assert(pr->p_nr < NR_PROCS);

	/* Tasks are kernel code: no FP registers, no save area. */
	if (pr->p_nr >= 0) {
		pr->p_seg.fpu_state = (char *)&fpu_states[pr->p_nr];
		memset(pr->p_seg.fpu_state, 0, FPU_STATE_SIZE);
	} else
		pr->p_seg.fpu_state = NULL;

	pr->p_seg.p_fsbase = 0;
	pr->p_seg.p_gsbase = 0;
	forget_segbases(pr);

	/* A zero trapno also makes the first way out an IRET, which loads
	 * rcx and r11 where SYSRET would not. */
	memset(&pr->p_reg, 0, sizeof(pr->p_reg));

	if (iskerneln(pr->p_nr)) {
		pr->p_reg.psw = INIT_TASK_PSW;
		pr->p_reg.cs = KERN_CS_SELECTOR;
		pr->p_reg.ss = KERN_DS_SELECTOR;
	} else {
		pr->p_reg.psw = INIT_PSW;
		pr->p_reg.cs = USER_CS_SELECTOR;
		pr->p_reg.ss = USER_DS_SELECTOR;
	}
}

/*===========================================================================*
 *				arch_proc_init				     *
 *===========================================================================*/
void
arch_proc_init(struct proc *pr, const vir_bytes ip, const vir_bytes sp,
	const vir_bytes ps_str, char *name)
{
	arch_proc_reset(pr);
	strlcpy(pr->p_name, name, sizeof(pr->p_name));

	pr->p_reg.pc = ip;
	pr->p_reg.sp = sp;

	/* As lib/csu/arch/x86_64/crt0.S wants it, which is NetBSD's file:
	 * ps_strings in rbx, and in rcx and rdx - the run-time linker's
	 * object and cleanup function - the zeroes left by the reset. */
	pr->p_reg.bx = ps_str;
}

/*===========================================================================*
 *				arch_thread_init			     *
 *===========================================================================*/
/*
 * After arch_proc_reset(): a thread of 'owner', entered at pc as if called
 * with one argument.  The stack is the caller's business, return address and
 * alignment included.
 */
void
arch_thread_init(struct proc *pr, const struct proc *owner, vir_bytes pc,
	vir_bytes sp, vir_bytes arg, vir_bytes tls)
{
	pr->p_seg.p_cr3 = owner->p_seg.p_cr3;
	pr->p_seg.p_cr3_v = owner->p_seg.p_cr3_v;
	pr->p_seg.p_fsbase = tls;

	pr->p_reg.pc = pc;
	pr->p_reg.sp = sp;
	pr->p_reg.di = arg;
}

/*===========================================================================*
 *				arch_proc_setcontext			     *
 *===========================================================================*/
void
arch_proc_setcontext(struct proc *p, struct stackframe_s *state, int isuser,
	int trapstyle)
{
	reg_t psw = p->p_reg.psw;

	if (state != &p->p_reg)
		memcpy(&p->p_reg, state, sizeof(*state));

	/*
	 * Whatever the context says, the process returns to user mode with
	 * its own segments, interrupts on, and - rcx and r11 now meaning
	 * something - by IRET.
	 */
	p->p_reg.cs = USER_CS_SELECTOR;
	p->p_reg.ss = USER_DS_SELECTOR;
	p->p_reg.trapno = 0;
	if (state != &p->p_reg)
		p->p_reg.psw = (psw & ~PSW_USER) | (state->psw & PSW_USER);

	/* Tell the rest of the kernel not to touch this context again. */
	p->p_misc_flags |= MF_CONTEXT_SET;

	if (!(p->p_rts_flags)) {
		printf("WARNING: setting full context of runnable process\n");
		print_proc(p);
		util_stacktrace();
	}
}

/*===========================================================================*
 *			arch_set_secondary_ipc_return			     *
 *===========================================================================*/
void
arch_set_secondary_ipc_return(struct proc *p, u32_t val)
{
	p->p_reg.dx = val;
}

reg_t
arch_get_sp(struct proc *p)
{
	return p->p_reg.sp;
}

/*===========================================================================*
 *				arch_do_syscall				     *
 *===========================================================================*/
void
arch_do_syscall(struct proc *proc)
{
	/* do_ipc assumes that it's running because of the current process */
	assert(proc == get_cpulocal_var(proc_ptr));

	/* Call number in rax, endpoint in rdi, message in rsi. */
	proc->p_reg.retreg = do_ipc(proc->p_reg.retreg, proc->p_reg.di,
	    proc->p_reg.si);
}

/*===========================================================================*
 *				cpu_identify				     *
 *===========================================================================*/
void
cpu_identify(void)
{
	u32_t r[4], max;
	struct cpu_info *ci = &cpu_info[cpuid];

	cpuid_count(0, 0, r);
	max = r[0];

	if (r[1] == 0x756e6547 && r[3] == 0x49656e69 && r[2] == 0x6c65746e)
		ci->vendor = CPU_VENDOR_INTEL;		/* GenuineIntel */
	else if (r[1] == 0x68747541 && r[3] == 0x69746e65 && r[2] == 0x444d4163)
		ci->vendor = CPU_VENDOR_AMD;		/* AuthenticAMD */
	else
		ci->vendor = CPU_VENDOR_UNKNOWN;

	if (max == 0)
		return;

	cpuid_count(1, 0, r);
	ci->family = (r[0] >> 8) & 0xf;
	if (ci->family == 0xf)
		ci->family += (r[0] >> 20) & 0xff;
	ci->model = (r[0] >> 4) & 0xf;
	if (ci->family == 0x6 || ci->family >= 0xf)
		ci->model += ((r[0] >> 16) & 0xf) << 4;
	ci->stepping = r[0] & 0xf;
	ci->flags[0] = r[2];
	ci->flags[1] = r[3];
}

/*===========================================================================*
 *				cpu_features				     *
 *===========================================================================*/
/*
 * Turn on what keeps the kernel from being talked into using a process's
 * memory: SMEP (never execute it) and SMAP (never read or write it but where
 * the code says STAC).  Both are absent from older processors, which then
 * run without.
 */
static void
cpu_features(void)
{
	u32_t r[4];
	u64_t cr4 = read_cr4();

	cpuid_count(0, 0, r);
	if (r[0] >= 7) {
		cpuid_count(7, 0, r);
		if (r[1] & (1U << 7))
			cr4 |= AMD64_CR4_SMEP;
		if (r[1] & (1U << 20))
			cr4 |= AMD64_CR4_SMAP;
	}

	write_cr4(cr4);
	cpu_smap = (cr4 & AMD64_CR4_SMAP) != 0;
}

/*===========================================================================*
 *				arch_init				     *
 *===========================================================================*/
void
arch_init(void)
{
	cpu_features();
#ifdef CONFIG_SMP
	lockwd_cpu_init();
#endif
}

/*===========================================================================*
 *			  arch_finish_switch_to_user			     *
 *===========================================================================*/
struct proc *
arch_finish_switch_to_user(void)
{
	struct proc *p = get_cpulocal_var(proc_ptr);
	unsigned cpu = cpuid;

	if (p->p_misc_flags & MF_STEP)
		p->p_reg.psw |= PSW_TF;
	else
		p->p_reg.psw &= ~PSW_TF;

	/* A process that could not be interrupted would never lose the CPU. */
	p->p_reg.psw |= PSW_IF | PSW_MBO;

	/*
	 * Both IRET and SYSRET fault on an address that is not canonical, and
	 * they fault in the kernel with the process's registers half loaded.
	 * A program counter outside the lower half can only have been put
	 * there - by a debugger, by a forged signal context - so send the
	 * process to an address that is canonical and never mapped for it:
	 * it takes the page fault it asked for, in user mode.
	 */
	if (p->p_reg.pc >= USER_VA_END) {
		p->p_reg.pc = KERNEL_VA_OFFSET;
		p->p_reg.trapno = 0;
	}

	if (fsbase_owner[cpu] != p || fsbase_loaded[cpu] != p->p_seg.p_fsbase) {
		wrmsr(MSR_FS_BASE, p->p_seg.p_fsbase);
		fsbase_owner[cpu] = p;
		fsbase_loaded[cpu] = p->p_seg.p_fsbase;
	}

	if (gsbase_loaded[cpu] != p->p_seg.p_gsbase ||
	    (gsbase_loaded[cpu] != 0 && gsbase_owner[cpu] != p)) {
		wrmsr(MSR_KERNEL_GS_BASE, p->p_seg.p_gsbase);
		gsbase_owner[cpu] = p;
		gsbase_loaded[cpu] = p->p_seg.p_gsbase;
	}

	return p;
}

/*===========================================================================*
 *				do_ser_debug				     *
 *===========================================================================*/
void
do_ser_debug(void)
{
	/* Nothing in the kernel reads the console yet. */
}

int
arch_cache_range(struct proc *caller, vir_bytes addr, vir_bytes len, int op)
{
	/* DMA is coherent with the caches on a PC: the honest answer is that
	 * everything asked for is already so. */
	return OK;
}

void
arch_cache_info(vir_bytes *ctr, vir_bytes *clidr)
{
	*ctr = 0;
	*clidr = 0;
}
