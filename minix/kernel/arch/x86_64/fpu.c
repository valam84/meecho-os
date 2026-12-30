/*
 * The x87 and SSE registers: whose they are, and when they change hands.
 *
 * Lazily, as on the other ports: CR0.TS makes the first instruction that
 * touches them trap, and only then are the owner's registers saved and the
 * newcomer's loaded.  The kernel itself is built without them, and so are
 * the libraries it is linked with.
 *
 * Two debts.  Processors that speculate past the trap can leak the owner's
 * registers to whoever runs next ("Lazy FP", CVE-2018-3665); those need the
 * registers switched eagerly.  And AVX stays off - CR4.OSXSAVE clear, which
 * CPUID reports, so programs do not try - until there is an XSAVE area to
 * put it in.
 */

#include "kernel/kernel.h"
#include "kernel/proc.h"

#include <assert.h>
#include <string.h>

#include <machine/fpu.h>

#include "archconst.h"
#include "arch_proto.h"

#define FPU_CONTROL_INIT	0x037f	/* extended precision, all masked */
#define MXCSR_INIT		0x1f80	/* round to nearest, all masked */
#define MXCSR_MASK_DEFAULT	0xffbf

/* MXCSR bits this processor knows; loading any other is a fault. */
static u32_t mxcsr_mask;

/*===========================================================================*
 *				fpu_init				     *
 *===========================================================================*/
void
fpu_init(void)
{
	static struct fpu_state probe __aligned(FPU_ALIGN);

	write_cr0((read_cr0() & ~(u64_t)AMD64_CR0_EM) | AMD64_CR0_MP |
	    AMD64_CR0_NE);
	write_cr4(read_cr4() | AMD64_CR4_OSFXSR | AMD64_CR4_OSXMMEXCPT);
	clts();
	__asm__ volatile("fninit; fxsave64 %0" : "=m"(probe));
	mxcsr_mask = probe.fp_mxcsr_mask ? probe.fp_mxcsr_mask :
	    MXCSR_MASK_DEFAULT;

	/* SSE2 is part of the architecture; there is nothing to probe. */
	get_cpulocal_var(fpu_presence) = 1;

	enable_fpu_exception();
}

void
enable_fpu_exception(void)
{
	u64_t cr0 = read_cr0();

	if (!(cr0 & AMD64_CR0_TS))
		write_cr0(cr0 | AMD64_CR0_TS);
}

void
disable_fpu_exception(void)
{
	clts();
}

/*===========================================================================*
 *				save_local_fpu				     *
 *===========================================================================*/
void
save_local_fpu(struct proc *pr, int retain __unused)
{
	struct fpu_state *state = (struct fpu_state *)pr->p_seg.fpu_state;

	if (!is_fpu())
		return;

	assert(state);

	/* FXSAVE leaves the registers as they are, so retain or not is one. */
	__asm__ volatile("fxsave64 %0" : "=m"(*state));
}

void
save_fpu(struct proc *pr)
{
	if (get_cpulocal_var(fpu_owner) == pr) {
		disable_fpu_exception();
		save_local_fpu(pr, TRUE /*retain*/);
	}
}

/*===========================================================================*
 *				restore_fpu				     *
 *===========================================================================*/
int
restore_fpu(struct proc *pr)
{
	struct fpu_state *state = (struct fpu_state *)pr->p_seg.fpu_state;

	assert(state);

	if (!proc_used_fpu(pr)) {
		memset(state, 0, FPU_STATE_SIZE);
		state->fp_control = FPU_CONTROL_INIT;
		state->fp_mxcsr = MXCSR_INIT;
		pr->p_misc_flags |= MF_FPU_INITIALIZED;
	}

	/*
	 * The area may have come from the process, by way of sigreturn or
	 * setmcontext.  Of all its fields only this one can make the load
	 * fault, and the fault would be the kernel's.
	 */
	state->fp_mxcsr &= mxcsr_mask;

	__asm__ volatile("fxrstor64 %0" :: "m"(*state));

	return OK;
}

/*===========================================================================*
 *				fpu_sigcontext				     *
 *===========================================================================*/
void
fpu_sigcontext(struct proc *pr, struct sigframe_sigcontext *fr,
	struct sigcontext *sc)
{
	(void)fr;

	if (!proc_used_fpu(pr))
		return;

	/* The live owner has the newest copy. */
	save_fpu(pr);
	assert(sizeof(sc->sc_fpu_state) == FPU_STATE_SIZE);
	memcpy(&sc->sc_fpu_state, pr->p_seg.fpu_state, FPU_STATE_SIZE);
}
