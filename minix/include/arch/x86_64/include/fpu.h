#ifndef _AMD64_FPU_H
#define _AMD64_FPU_H

/*
 * The x87 and SSE state of a process, as FXSAVE64 lays it out.
 *
 * SSE2 is part of the architecture, so unlike on i386 there is no second,
 * FNSAVE format to carry beside this one.  AVX state is not in here: the
 * kernel leaves CR4.OSXSAVE clear, so AVX instructions fault and CPUID tells
 * programs not to use them.
 */

#include <stdint.h>

#define FPU_ALIGN	16	/* FXSAVE faults on anything less */

struct fpu_state {
	uint16_t	fp_control;
	uint16_t	fp_status;
	uint8_t		fp_tag;		/* abridged */
	uint8_t		fp_reserved0;
	uint16_t	fp_opcode;
	uint64_t	fp_rip;
	uint64_t	fp_rdp;
	uint32_t	fp_mxcsr;
	uint32_t	fp_mxcsr_mask;
	uint64_t	fp_st_regs[8 * 2];	/* 80-bit values, padded */
	uint64_t	fp_xmm_regs[16 * 2];
	uint64_t	fp_reserved1[12];
};

#define FPU_STATE_SIZE	sizeof(struct fpu_state)	/* 512 */
#define FPU_XFP_SIZE	512

#endif /* _AMD64_FPU_H */
