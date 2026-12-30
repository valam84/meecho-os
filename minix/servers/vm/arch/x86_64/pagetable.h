#ifndef _PAGETABLE_H
#define _PAGETABLE_H 1

#include <stdint.h>
#include <machine/vm.h>

#include "vm.h"

/*
 * Four levels of translation, seen through a file written for two.
 *
 * The shape is the aarch64 port's, and arch/aarch64/pagetable.h explains it
 * at length.  In short: the four page directories of a process (512 entries
 * of 2 MiB each) are allocated side by side and read as one flat array,
 * pt_dir; above them stand a PML4 and a PDPT that pt_root_init() writes once.
 * One block of six pages, and a process address space of 4 GiB.
 *
 * What differs is the kernel.  There is one root register here, so the kernel
 * is in every process's tables - but in a slot of the PML4 this file never
 * looks at (KERNEL_VA_OFFSET is entry 256; a process lives under entry 0).
 * The kernel puts it there itself, when it is given the root in
 * VMCTL_SETADDRSPACE, so VM has nothing to map and nothing to reserve, and
 * ARCH_VM_KERNEL_IN_PROC_PT is zero as it is on aarch64.  The one duty that
 * leaves is not to touch that slot once a root has been handed over, and
 * pt_root_init() runs only before.
 */
typedef u64_t pt_entry_t;

#define VM_PAGE_SIZE		AMD64_PAGE_SIZE

/* The leaf level: a page table, 512 entries of one page each. */
#define ARCH_VM_PT_ENTRIES	AMD64_VM_PT_ENTRIES
#define ARCH_VM_PTE(v)		AMD64_VM_INDEX(v, 3)

/* The directory: the four page directories read as one array. */
#define ARCH_VM_DIR_ENTRIES	2048
#define ARCH_VM_PDE(v)		((unsigned long)(v) >> AMD64_VM_L2_SHIFT)

/* PML4, PDPT, then the four page directories. */
#define ARCH_PT_SPINE_PAGES	2
#define ARCH_PT_DIR_PAGES	(ARCH_VM_DIR_ENTRIES / AMD64_VM_PT_ENTRIES)
#define ARCH_PAGEDIR_SIZE	\
	((ARCH_PT_SPINE_PAGES + ARCH_PT_DIR_PAGES) * VM_PAGE_SIZE)

/* CR3 wants a page-aligned table; the rest is reached through entries. */
#define ARCH_PAGEDIR_ALIGN	VM_PAGE_SIZE

/* Where the directory starts inside the block. */
#define ARCH_PT_DIR_OFFSET	(ARCH_PT_SPINE_PAGES * VM_PAGE_SIZE)

#define ARCH_BIG_PAGE_SIZE	AMD64_VM_L2_PAGE_SIZE
#define ARCH_VM_IS_BIGPAGE(e)	\
	(((e) & AMD64_VM_PRESENT) && ((e) & AMD64_VM_PS))

/*
 * Mapping flags.
 *
 * Pages are executable, as on the other ports: MINIX's region flags do not
 * say which hold code, so there is nothing to set NX from yet.
 */
#define PTF_WRITE	AMD64_VM_WRITE
#define PTF_READ	0UL
#define PTF_PRESENT	AMD64_VM_PRESENT
#define PTF_USER	AMD64_VM_USER
#define PTF_SUPER	0UL

/*
 * Cacheability is an index into the PAT, and these are its first entries as
 * the CPU resets them.  Entry 1 is write-through there; the kernel makes it
 * write-combining (prot_cpu_init(), protect.c), which nothing else here asks for.
 */
#define PTF_CACHEWB	0UL
#define PTF_CACHEWT	0UL
#define PTF_NOCACHE	(AMD64_VM_PWT | AMD64_VM_PCD)	/* entry 3: UC */
#define PTF_WC		AMD64_VM_PWT			/* entry 1: WC */

#define PTF_ALLFLAGS	(PTF_READ | PTF_WRITE | PTF_PRESENT | PTF_USER | \
			 PTF_NOCACHE | PTF_WC)

/* The same under the names pagetable.c uses when it writes an entry. */
#define ARCH_VM_PTE_PRESENT	PTF_PRESENT
#define ARCH_VM_PTE_USER	PTF_USER
#define ARCH_VM_PTE_RW		PTF_WRITE
#define ARCH_VM_PTE_RO		0UL
#define ARCH_VM_PTE_CACHED	0UL
#define ARCH_VM_PTE_SUPER	0UL

#define ARCH_VM_PDE_PRESENT	AMD64_VM_PRESENT
#define ARCH_VM_PDE_MASK	AMD64_VM_ADDR_MASK
#define ARCH_VM_ADDR_MASK	AMD64_VM_ADDR_MASK

/* Permissions are the leaf's business: every level above allows all. */
#define ARCH_VM_PTE_ISWRITABLE(e)	((e) & AMD64_VM_WRITE)
#define ARCH_VM_PDE_MAKE(phys, flags)	\
	(((phys) & AMD64_VM_ADDR_MASK) | (flags) | \
	 AMD64_VM_PRESENT | AMD64_VM_WRITE | AMD64_VM_USER)

#define ARCH_VM_KERNEL_IN_PROC_PT	0

/* The pages the kernel publishes to processes go above their own space. */
#define ARCH_KERNMAP_BASE	((vir_bytes)VM_DATATOP)

/* Page fault error code, as the CPU pushes it. */
#define PFERR_NOPAGE(e)	(!((e) & AMD64_VM_PFE_P))
#define PFERR_PROT(e)	((e) & AMD64_VM_PFE_P)
#define PFERR_WRITE(e)	((e) & AMD64_VM_PFE_W)
#define PFERR_READ(e)	(!((e) & AMD64_VM_PFE_W))

#endif
