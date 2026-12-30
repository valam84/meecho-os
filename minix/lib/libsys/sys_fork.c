#include "syslib.h"

#include <string.h>

int sys_fork(parent, child, child_endpoint, flags, msgaddr)
endpoint_t parent;		/* process doing the fork */
endpoint_t child;		/* which proc has been created by the fork */
endpoint_t *child_endpoint;
u32_t flags;
vir_bytes *msgaddr;
{
/* A process has forked.  Tell the kernel. */

  message m;
  int r;

  m.m_lsys_krn_sys_fork.endpt = parent;
  m.m_lsys_krn_sys_fork.slot = child;
  m.m_lsys_krn_sys_fork.flags = flags;
  r = _kernel_call(SYS_FORK, &m);
  *child_endpoint = m.m_krn_lsys_sys_fork.endpt;
  *msgaddr = m.m_krn_lsys_sys_fork.msgaddr;
  return r;
}

/*
 * A thread of 'ep': 'slot' starts running at pc, with one argument, on the
 * stack at sp, in the address space of ep's process.
 */
int
sys_thread(endpoint_t ep, int slot, vir_bytes pc, vir_bytes sp, vir_bytes arg,
	vir_bytes tls, endpoint_t *thread_ep)
{
  message m;
  int r;

  memset(&m, 0, sizeof(m));
  m.m_lsys_krn_sys_fork.endpt = ep;
  m.m_lsys_krn_sys_fork.slot = slot;
  m.m_lsys_krn_sys_fork.flags = PFF_THREAD;
  m.m_lsys_krn_sys_fork.pc = pc;
  m.m_lsys_krn_sys_fork.sp = sp;
  m.m_lsys_krn_sys_fork.arg = arg;
  m.m_lsys_krn_sys_fork.tls = tls;
  if ((r = _kernel_call(SYS_FORK, &m)) == OK)
	*thread_ep = m.m_krn_lsys_sys_fork.endpt;
  return r;
}
