#ifndef __SYS_VM_AMD64_H__
#define __SYS_VM_AMD64_H__
/*
amd64/vm.h
*/

/*
 * Four-level paging: 4 KiB pages, 48-bit virtual addresses, 512 entries of
 * 8 bytes in a table at every level.
 */

#define AMD64_PAGE_SHIFT	12
#ifdef __ASSEMBLER__
#define AMD64_PAGE_SIZE		(1 << AMD64_PAGE_SHIFT)
#else
#define AMD64_PAGE_SIZE		(1UL << AMD64_PAGE_SHIFT)
#endif

#define AMD64_VM_PT_ENTRIES	512
#define AMD64_VM_PT_ENT_SIZE	8
#define AMD64_VM_PT_SIZE	(AMD64_VM_PT_ENTRIES * AMD64_VM_PT_ENT_SIZE)

/* Levels counted from the top, as in the aarch64 port: 0 is the PML4. */
#define AMD64_VM_L0_SHIFT	39	/* 512 GiB per entry: tables only */
#define AMD64_VM_L1_SHIFT	30	/* 1 GiB: page (if CPUID says) or table */
#define AMD64_VM_L2_SHIFT	21	/* 2 MiB: page or table */
#define AMD64_VM_L3_SHIFT	12	/* 4 KiB: page */
#define AMD64_VM_LEVEL_SHIFT(l)	(AMD64_VM_L0_SHIFT - 9 * (l))
#define AMD64_VM_INDEX(va, l)	\
	(((va) >> AMD64_VM_LEVEL_SHIFT(l)) & (AMD64_VM_PT_ENTRIES - 1))
#define AMD64_VM_L2_PAGE_SIZE	(1UL << AMD64_VM_L2_SHIFT)

/* Bits of an entry, any level unless said otherwise. */
#define AMD64_VM_PRESENT	(1UL << 0)
#define AMD64_VM_WRITE		(1UL << 1)
#define AMD64_VM_USER		(1UL << 2)
#define AMD64_VM_PWT		(1UL << 3)
#define AMD64_VM_PCD		(1UL << 4)
#define AMD64_VM_ACC		(1UL << 5)
#define AMD64_VM_DIRTY		(1UL << 6)
#define AMD64_VM_PS		(1UL << 7)	/* levels 1, 2: a page */
#define AMD64_VM_PAT		(1UL << 7)	/* level 3 */
#define AMD64_VM_GLOBAL		(1UL << 8)
#define AMD64_VM_NX		(1UL << 63)

#define AMD64_VM_ADDR_MASK	0x000ffffffffff000UL
#define AMD64_VM_PFA(e)		((e) & AMD64_VM_ADDR_MASK)

/* CR0 bits */
#define AMD64_CR0_PE		0x00000001
#define AMD64_CR0_MP		0x00000002
#define AMD64_CR0_EM		0x00000004
#define AMD64_CR0_TS		0x00000008
#define AMD64_CR0_NE		0x00000020
#define AMD64_CR0_WP		0x00010000
#define AMD64_CR0_NW		0x20000000
#define AMD64_CR0_CD		0x40000000
#define AMD64_CR0_PG		0x80000000

/* CR4 bits */
#define AMD64_CR4_PAE		0x00000020
#define AMD64_CR4_PGE		0x00000080
#define AMD64_CR4_OSFXSR	0x00000200
#define AMD64_CR4_OSXMMEXCPT	0x00000400
#define AMD64_CR4_SMEP		0x00100000
#define AMD64_CR4_SMAP		0x00200000

/* Page fault error code. */
#define AMD64_VM_PFE_P		0x01	/* protection violation, not absence */
#define AMD64_VM_PFE_W		0x02	/* caused by a write */
#define AMD64_VM_PFE_U		0x04	/* the CPU was in user mode */
#define AMD64_VM_PFE_RSVD	0x08	/* a reserved bit was set */
#define AMD64_VM_PFE_I		0x10	/* caused by an instruction fetch */

/* CPUID function 1 */
#define CPUID1_EDX_FPU		(1L)		/* FPU presence */
#define CPUID1_EDX_PSE		(1L <<  3)	/* Page Size Extension */
#define CPUID1_EDX_TSC		(1L <<  4)	/* Timestamp counter present */
#define CPUID1_EDX_PAE		(1L <<  6)	/* Physical Address Extension */
#define CPUID1_EDX_APIC_ON_CHIP (1L <<  9)	/* APIC is present on the chip */
#define CPUID1_EDX_SYSENTER	(1L << 11)	/* Intel SYSENTER */
#define CPUID1_EDX_PGE		(1L << 13)	/* Page Global (bit) Enable */
#define CPUID1_EDX_FXSR		(1L << 24)
#define CPUID1_EDX_SSE		(1L << 25)
#define CPUID1_EDX_SSE2		(1L << 26)
#define CPUID1_EDX_HTT		(1L << 28)	/* Supports HTT */
#define CPUID1_ECX_SSE3		(1L)
#define CPUID1_ECX_SSSE3	(1L <<  9)
#define CPUID1_ECX_SSE4_1	(1L << 19)
#define CPUID1_ECX_SSE4_2	(1L << 20)

#define CPUID_EF_EDX_SYSENTER	(1L << 11)	/* SYSCALL/SYSRET */

#ifndef __ASSEMBLY__

#include <minix/type.h>

/* structure used by VM to pass data to the kernel while enabling paging */
struct vm_ep_data {
	struct mem_map	* mem_map;
	vir_bytes	data_seg_limit;
};
#endif

#endif /* __SYS_VM_AMD64_H__ */
