/* The kernel call implemented in this file:
 *   m_type:	SYS_FORK
 *
 * The parameters for this kernel call are:
 *   m_lsys_krn_sys_fork.endpt		(parent, process that forked)
 *   m_lsys_krn_sys_fork.slot		(child's process table slot)
 *   m_lsys_krn_sys_fork.flags		(fork flags)
 *   m_lsys_krn_sys_fork.{pc,sp,arg,tls} (PFF_THREAD: where to start)
 *   m_krn_lsys_sys_fork.endpt		(endpoint of the child)
 *   m_krn_lsys_sys_fork.msgaddr	(new memory map for the child)
 */

#include "kernel/system.h"
#include "kernel/vm.h"
#include <signal.h>
#include <string.h>
#include <assert.h>

#include <minix/endpoint.h>
#include <minix/u64.h>

/*
 * Whether this architecture keeps the FP register file in an area of its own
 * that p_seg.fpu_state points at, and how big that area is.
 *
 * i386, x86_64 and aarch64 do; earm has no such area and needs none of the lines
 * that follow. The struct copy below hands the child the parent's pointer
 * along with everything else, so the pointer has to be put back and the
 * contents copied instead. Miss that and the two share one save area for as
 * long as the child does not exec - exec calls arch_proc_init(), and that
 * calls arch_proc_reset(), which hands the slot its own area back - and the
 * lazy FP switch then loads each of them with whatever the other left behind.
 * Discussed in PORTING-LOG.md, "Один регистр SIMD".
 */
#if defined(__i386__)
#define FPU_SAVE_AREA_SIZE	FPU_XFP_SIZE
#elif defined(__aarch64__) || defined(__x86_64__)
#define FPU_SAVE_AREA_SIZE	FPU_STATE_SIZE
#endif

#if USE_FORK

/*===========================================================================*
 *				fork_thread				     *
 *===========================================================================*/
static int
fork_thread(struct proc *rpp, struct proc *rpc, message *m_ptr)
{
/* A thread: a slot of its own in the address space of rpp, starting at a
 * function with one argument on a stack of its own.  Nothing of what rpp was
 * doing is its business, so - unlike a forked child - it does not start out
 * as a copy of rpp's registers, and rpp may be in any state.
 */
#if defined(__aarch64__) || defined(__x86_64__)
  struct proc *owner = proc_owner(rpp);
  proc_nr_t nr = m_ptr->m_lsys_krn_sys_fork.slot;
  int gen;

  /* A service has privileges of its own, bound to one slot. */
  if ((priv(rpp)->s_flags & SYS_PROC) || nr < 0) return(EPERM);

  /* On most fronts the slot is as new as a cleared one; what is taken over
   * is what makes it a user process like the owner: privileges, scheduling,
   * name - and the address space, page table, tag and all.
   */
  gen = _ENDPOINT_G(rpc->p_endpoint);
  if (++gen >= _ENDPOINT_MAX_GENERATION)
	gen = 1;

  memset(rpc, 0, sizeof(*rpc));
  rpc->p_magic = PMAGIC;
  rpc->p_rts_flags = RTS_NO_QUANTUM;	/* until it's scheduled */
  rpc->p_nr = nr;
  rpc->p_endpoint = _ENDPOINT(gen, nr);
  rpc->p_priv = owner->p_priv;
  rpc->p_priority = owner->p_priority;
  rpc->p_quantum_size_ms = owner->p_quantum_size_ms;
  rpc->p_scheduler = owner->p_scheduler;
  rpc->p_cpu = owner->p_cpu;
#ifdef CONFIG_SMP
  memcpy(rpc->p_cpu_mask, owner->p_cpu_mask, sizeof(rpc->p_cpu_mask));
  bits_fill(rpc->p_stale_tlb, CONFIG_MAX_CPUS);
#endif
  rpc->p_misc_flags = owner->p_misc_flags & MF_NICED;
  rpc->p_delivermsg.m_source = NONE;
  rpc->p_vmrequest.saved.reqmsg.m_source = NONE;
  (void) sigemptyset(&rpc->p_pending);
  strlcpy(rpc->p_name, owner->p_name, sizeof(rpc->p_name));
  reset_proc_accounting(rpc);
  cpuavg_init(&rpc->p_cpuavg);

  arch_proc_reset(rpc);		/* registers, FP area, no thread pointer */
  arch_thread_init(rpc, owner, m_ptr->m_lsys_krn_sys_fork.pc,
	m_ptr->m_lsys_krn_sys_fork.sp, m_ptr->m_lsys_krn_sys_fork.arg,
	m_ptr->m_lsys_krn_sys_fork.tls);

  rpc->p_owner = owner;
  rpc->p_nextthread = owner->p_nextthread;
  owner->p_nextthread = rpc;

  /* The page tables may be in VM's hands at this very moment. */
  if (RTS_ISSET(owner, RTS_VMINHIBIT))
	RTS_SET(rpc, RTS_VMINHIBIT);

  m_ptr->m_krn_lsys_sys_fork.endpt = rpc->p_endpoint;
  m_ptr->m_krn_lsys_sys_fork.msgaddr = 0;

  return OK;
#else
  return ENOSYS;
#endif
}

/*===========================================================================*
 *				do_fork					     *
 *===========================================================================*/
int do_fork(struct proc * caller, message * m_ptr)
{
/* Handle sys_fork().
 * m_lsys_krn_sys_fork.endpt has forked.
 * The child is m_lsys_krn_sys_fork.slot.
 */
#ifdef FPU_SAVE_AREA_SIZE
  char *old_fpu_save_area_p;
#endif
  register struct proc *rpc;		/* child process pointer */
  struct proc *rpp;			/* parent process pointer */
  int gen;
  int p_proc;
  int namelen;

  if(!isokendpt(m_ptr->m_lsys_krn_sys_fork.endpt, &p_proc))
	return EINVAL;

  rpp = proc_addr(p_proc);
  rpc = proc_addr(m_ptr->m_lsys_krn_sys_fork.slot);
  if (isemptyp(rpp) || ! isemptyp(rpc)) return(EINVAL);

  if (m_ptr->m_lsys_krn_sys_fork.flags & PFF_THREAD)
	return fork_thread(rpp, rpc, m_ptr);

  assert(!(rpp->p_misc_flags & MF_DELIVERMSG));

  /* needs to be receiving so we know where the message buffer is */
  if(!RTS_ISSET(rpp, RTS_RECEIVING)) {
	printf("kernel: fork not done synchronously?\n");
	return EINVAL;
  }

  /* make sure that the FPU context is saved in parent before copy */
  save_fpu(rpp);
  /* Copy parent 'proc' struct to child. And reinitialize some fields. */
  gen = _ENDPOINT_G(rpc->p_endpoint);
#ifdef FPU_SAVE_AREA_SIZE
  old_fpu_save_area_p = rpc->p_seg.fpu_state;
#endif
  *rpc = *rpp;				/* copy 'proc' struct */
#ifdef FPU_SAVE_AREA_SIZE
  rpc->p_seg.fpu_state = old_fpu_save_area_p;
  if(proc_used_fpu(rpp))
	memcpy(rpc->p_seg.fpu_state, rpp->p_seg.fpu_state, FPU_SAVE_AREA_SIZE);
#endif
  if(++gen >= _ENDPOINT_MAX_GENERATION)	/* increase generation */
	gen = 1;			/* generation number wraparound */
  rpc->p_nr = m_ptr->m_lsys_krn_sys_fork.slot;	/* this was obliterated by copy */
  rpc->p_endpoint = _ENDPOINT(gen, rpc->p_nr);	/* new endpoint of slot */
#if defined(__aarch64__) || defined(__x86_64__)
  /* The thread pointer is kept outside struct proc; by slot, so after
   * p_nr is the child's own (PORTING-LOG, "TLS").
   */
  arch_copy_tls(rpc, rpp);
#endif

  /* A thread that forks is, in the child, all there is. */
  rpc->p_owner = NULL;
  rpc->p_nextthread = NULL;
  memset(&rpc->p_futex, 0, sizeof(rpc->p_futex));

  rpc->p_reg.retreg = 0;	/* child sees pid = 0 to know it is child */
  rpc->p_user_time = 0;		/* set all the accounting times to 0 */
  rpc->p_sys_time = 0;

  rpc->p_misc_flags &=
	~(MF_VIRT_TIMER | MF_PROF_TIMER | MF_SC_TRACE | MF_SPROF_SEEN | MF_STEP);
  rpc->p_virt_left = 0;		/* disable, clear the process-virtual timers */
  rpc->p_prof_left = 0;

  /* Mark process name as being a forked copy */
  namelen = strlen(rpc->p_name);
#define FORKSTR "*F"
  if(namelen+strlen(FORKSTR) < sizeof(rpc->p_name))
	strcat(rpc->p_name, FORKSTR);

  /* the child process is not runnable until it's scheduled. */
  RTS_SET(rpc, RTS_NO_QUANTUM);
  reset_proc_accounting(rpc);

  rpc->p_cpu_time_left = 0;
  rpc->p_cycles = 0;
  rpc->p_kcall_cycles = 0;
  rpc->p_kipc_cycles = 0;

  rpc->p_tick_cycles = 0;
  cpuavg_init(&rpc->p_cpuavg);

  /* If the parent is a privileged process, take away the privileges from the 
   * child process and inhibit it from running by setting the NO_PRIV flag.
   * The caller should explicitly set the new privileges before executing.
   */
  if (priv(rpp)->s_flags & SYS_PROC) {
      rpc->p_priv = priv_addr(USER_PRIV_ID);
      rpc->p_rts_flags |= RTS_NO_PRIV;
  }

  /* Calculate endpoint identifier, so caller knows what it is. */
  m_ptr->m_krn_lsys_sys_fork.endpt = rpc->p_endpoint;
  m_ptr->m_krn_lsys_sys_fork.msgaddr = rpp->p_delivermsg_vir;

  /* Don't schedule process in VM mode until it has a new pagetable. */
  if(m_ptr->m_lsys_krn_sys_fork.flags & PFF_VMINHIBIT) {
  	RTS_SET(rpc, RTS_VMINHIBIT);
  }

  /* 
   * Only one in group should have RTS_SIGNALED, child doesn't inherit tracing.
   */
  RTS_UNSET(rpc, (RTS_SIGNALED | RTS_SIG_PENDING | RTS_P_STOP));
  (void) sigemptyset(&rpc->p_pending);

#if defined(__i386__) || defined(__x86_64__)
  rpc->p_seg.p_cr3 = 0;
  rpc->p_seg.p_cr3_v = NULL;
#elif defined(__arm__)
  rpc->p_seg.p_ttbr = 0;
  rpc->p_seg.p_ttbr_v = NULL;
#endif

  return OK;
}

#endif /* USE_FORK */
