#ifndef _AMD64_TYPES_H
#define _AMD64_TYPES_H

#include <minix/sys_config.h>
#include <machine/stackframe.h>
#include <machine/fpu.h>
#include <sys/cdefs.h>

/* The part of struct proc that is about address space and lazy state. */
typedef struct segframe {
	reg_t	p_cr3;		/* page table root, physical */
	u64_t	*p_cr3_v;	/* the same table through the direct map */
	char	*fpu_state;	/* FXSAVE area */
	reg_t	p_fsbase;	/* thread pointer: the FS segment base */
	reg_t	p_gsbase;	/* the GS segment base; zero for most */
} segframe_t;

struct cpu_info {
	u8_t	vendor;
	u8_t	family;
	u8_t	model;
	u8_t	stepping;
	u32_t	freq;		/* in MHz */
	u32_t	flags[2];
};

typedef u32_t atomic_t;	/* access to an aligned 32bit value is atomic */

#endif /* #ifndef _AMD64_TYPES_H */
