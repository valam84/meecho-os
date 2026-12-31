/* The kernel call implemented in this file:
 *   m_type:	SYS_VMCTL
 *
 * The parameters for this kernel call are:
 *   	SVMCTL_WHO	which process
 *    	SVMCTL_PARAM	set this setting (VMCTL_*)
 *    	SVMCTL_VALUE	to this value
 */

#include "kernel/system.h"

#include <assert.h>
#include <minix/type.h>

#include <machine/vm.h>

#include "arch_proto.h"

/*===========================================================================*
 *				set_cr3					     *
 *===========================================================================*/
static int
set_cr3(struct proc *p, phys_bytes cr3, u64_t *v)
{
	/* The kernel is about to write in it and then to run on it. */
	if (cr3 == 0 || (cr3 & (AMD64_PAGE_SIZE - 1)) != 0 || !pg_is_ram(cr3))
		return EINVAL;

	/* A new address space under running threads would leave them in the
	 * old one; exec waits until there are none. */
	assert(p->p_owner == NULL && p->p_nextthread == NULL);

	pg_share_kernel(cr3);

	p->p_seg.p_cr3 = cr3;
	p->p_seg.p_cr3_v = v;

	/* Even if the number is the same: the table may be a new one. */
	if (p == get_cpulocal_var(ptproc))
		write_cr3(cr3);

	if (p->p_nr == VM_PROC_NR) {
		if (arch_enable_paging(p) != OK)
			panic("arch_enable_paging failed");
	}

	RTS_UNSET(p, RTS_VMINHIBIT);

	return OK;
}

/*===========================================================================*
 *				arch_do_vmctl				     *
 *===========================================================================*/
int
arch_do_vmctl(register message *m_ptr, struct proc *p)
{
	switch (m_ptr->SVMCTL_PARAM) {
	case VMCTL_GET_PDBR:
		m_ptr->SVMCTL_VALUE = p->p_seg.p_cr3;
		return OK;

	case VMCTL_SETADDRSPACE:
		/* The field is an int; an address above 2 GiB is not
		 * negative. */
		return set_cr3(p, (phys_bytes)(u32_t)m_ptr->SVMCTL_PTROOT,
		    (u64_t *)m_ptr->SVMCTL_PTROOT_V);

	case VMCTL_FLUSHTLB:
		/*
		 * VM does not say whose mappings it changed.  Only the loaded
		 * address space can have entries in the TLB: without PCIDs,
		 * switching drops the rest.
		 */
		refresh_tlb();
		return OK;
	}

	printf("arch_do_vmctl: strange param %d\n", m_ptr->SVMCTL_PARAM);
	return EINVAL;
}
