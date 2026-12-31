
#include "syslib.h"

#include <string.h>
#include <minix/vm.h>

/*===========================================================================*
 *                                vm_fork				     *
 *===========================================================================*/
int vm_fork(endpoint_t ep, int slot, endpoint_t *childep)
{
    message m;
    int result;

    memset(&m, 0, sizeof(m));
    m.VMF_ENDPOINT = ep;
    m.VMF_SLOTNO = slot;

    result = _taskcall(VM_PROC_NR, VM_FORK, &m);

    *childep = m.VMF_CHILD_ENDPOINT;

    return(result);
}


/*
 * A thread of 'ep' in process slot 'slot': VM makes the slot part of the
 * process and has the kernel start it.
 */
int vm_thread(endpoint_t ep, int slot, vir_bytes pc, vir_bytes sp,
	vir_bytes arg, vir_bytes tls, endpoint_t *thread_ep)
{
    message m;
    int result;

    memset(&m, 0, sizeof(m));
    m.m_lsys_vm_thread.endpt = ep;
    m.m_lsys_vm_thread.slot = slot;
    m.m_lsys_vm_thread.pc = pc;
    m.m_lsys_vm_thread.sp = sp;
    m.m_lsys_vm_thread.arg = arg;
    m.m_lsys_vm_thread.tls = tls;

    result = _taskcall(VM_PROC_NR, VM_THREAD, &m);
    if (result == OK)
	*thread_ep = m.m_lsys_vm_thread.endpt;

    return(result);
}
