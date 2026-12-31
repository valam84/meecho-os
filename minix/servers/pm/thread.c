/* Threads: what a process has that the kernel can run, as many as it likes.
 *
 * A thread has a slot of its own in every process table - here, in the kernel,
 * in VFS, VM and SCHED - and with it an endpoint of its own.  So it blocks in
 * a call, waits for an answer, is interrupted and scheduled by itself, and no
 * server needs to know of threads to talk to one.  What it shares with the
 * other threads of its process each server takes care of: here, that is the
 * pid, the credentials, the disposition of signals, the children, the timers
 * and the exit.
 *
 * The slot of the main thread stands for the process.  It is there from the
 * first moment to the last, also when the main thread has called _lwp_exit()
 * and others go on.  mp_owner leads to it, from any thread.  Fields that every
 * thread has a copy of (credentials, signal dispositions) are read from the
 * nearest slot and written to all of them, with lwp_sync().
 *
 * A process with threads exits in two steps: lwp_exit_proc() stops all of
 * them and has VFS let go of each, and when the last is gone, lwp_proceed()
 * has the main thread, now the only one, exit as any process does.  An exec
 * goes the same way.  A thread cannot be ended while VFS or a subscriber to
 * process events is busy with it: it is LWP_DYING until then, stopped.
 *
 * The entry points into this file are:
 *   do_lwp_create:	start a thread
 *   do_lwp_exit:	end the calling thread
 *   do_lwp_self:	the id of the calling thread
 *   do_lwp_wait:	wait for a thread to end
 *   do_lwp_detach:	nobody will wait for a thread
 *   do_lwp_kill:	send a signal to a thread of the caller's process
 *   next_lwp:		the next thread of a process
 *   lwp_sync:		give a change of the process to all of its threads
 *   find_free_slot:	a slot for a new process or thread
 *   lwp_exit_proc:	a process with threads exits
 *   lwp_exec:		a process with threads execs
 *   lwp_exit:		end a thread
 *   lwp_gone:		VFS and the event subscribers are done with a thread
 *   lwp_proceed:	do what a process put off until its threads were gone
 */

#include "pm.h"
#include <minix/callnr.h>
#include <minix/com.h>
#include <minix/sched.h>
#include <minix/vm.h>
#include <assert.h>
#include <signal.h>
#include "mproc.h"

#define LAST_FEW	2	/* as in do_fork(): slots kept for root */

static void lwp_stop(struct mproc *rmp);
static void lwp_free(struct mproc *rmp);
static void lwp_recheck(struct mproc *owner);
static void lwp_kill_others(struct mproc *owner);

/*===========================================================================*
 *				next_lwp				     *
 *===========================================================================*/
struct mproc *
next_lwp(struct mproc *owner, struct mproc *rmp)
{
/* The thread after 'rmp' in the process of 'owner', NULL after the last. The
 * loop may free the slot it is at.
 */
  int nr = owner - mproc;

  if (owner->mp_nlwps == 0)
	return NULL;

  rmp = (rmp == owner) ? &mproc[0] : rmp + 1;
  for ( ; rmp < &mproc[NR_PROCS]; rmp++) {
	if ((rmp->mp_flags & (IN_USE | LWP_THREAD)) == (IN_USE | LWP_THREAD) &&
	    rmp->mp_owner == nr)
		return rmp;
  }
  return NULL;
}

/*===========================================================================*
 *				lwp_sync				     *
 *===========================================================================*/
void
lwp_sync(struct mproc *rmp)
{
/* Something of the process has changed, in the slot of this thread of it.
 * Every thread's slot has a copy; give them the new one.  mp_sigact needs no
 * such thing, there is one table and all point to it.
 */
  struct mproc *t, *owner = PROC_OF(rmp);

  if (!HAS_THREADS(owner))
	return;

  FOR_EACH_LWP(t, owner) {
	if (t == rmp)
		continue;
	t->mp_procgrp = rmp->mp_procgrp;
	t->mp_session = rmp->mp_session;
	t->mp_realuid = rmp->mp_realuid;
	t->mp_effuid = rmp->mp_effuid;
	t->mp_svuid = rmp->mp_svuid;
	t->mp_realgid = rmp->mp_realgid;
	t->mp_effgid = rmp->mp_effgid;
	t->mp_svgid = rmp->mp_svgid;
	t->mp_ngroups = rmp->mp_ngroups;
	memcpy(t->mp_sgroups, rmp->mp_sgroups, sizeof(t->mp_sgroups));
	t->mp_ignore = rmp->mp_ignore;
	t->mp_catch = rmp->mp_catch;
	t->mp_sigreturn = rmp->mp_sigreturn;
	t->mp_nice = rmp->mp_nice;
  }
}

/*===========================================================================*
 *				find_free_slot				     *
 *===========================================================================*/
int
find_free_slot(void)
{
/* A free slot of 'mproc'.  The caller has seen that there is one. */
  static int next = 0;
  int n;

  for (n = 0; n < NR_PROCS; n++) {
	next = (next + 1) % NR_PROCS;
	if (!(mproc[next].mp_flags & IN_USE))
		return next;
  }
  panic("no free process slot, %d in use", procs_in_use);
}

/*===========================================================================*
 *				find_lwp				     *
 *===========================================================================*/
static struct mproc *
find_lwp(struct mproc *owner, int lid)
{
  struct mproc *t;

  FOR_EACH_LWP(t, owner) {
	if (t->mp_lid == lid)
		return t;
  }
  return NULL;
}

/*===========================================================================*
 *				do_lwp_create				     *
 *===========================================================================*/
int
do_lwp_create(void)
{
/* Start a thread: at a function, with one argument, on a stack and with a
 * thread pointer that the caller provides.
 */
  struct mproc *owner = PROC_OF(mp), *rmc;
  endpoint_t ep;
  message m;
  int i, r, slot, lid;

  /* A service is one thread: its privileges are those of one slot. */
  if (mp->mp_flags & PRIV_PROC)
	return EPERM;

  if (m_in.m_lc_pm_lwp_create.flags & ~PM_LWP_DETACHED)
	return EINVAL;

  /* A debugger knows of one thread. */
  if (owner->mp_tracer != NO_TRACER)
	return ENOTSUP;

  if (procs_in_use == NR_PROCS ||
      (procs_in_use >= NR_PROCS - LAST_FEW && mp->mp_effuid != 0))
	return EAGAIN;
  slot = find_free_slot();

  /* Ids are not used twice until they have all been used once. */
  lid = owner->mp_nextlid;
  do {
	lid = (lid == INT_MAX) ? 2 : lid + 1;
  } while (find_lwp(owner, lid) != NULL);

  if ((r = vm_thread(mp->mp_endpoint, slot, m_in.m_lc_pm_lwp_create.pc,
      m_in.m_lc_pm_lwp_create.sp, m_in.m_lc_pm_lwp_create.arg,
      m_in.m_lc_pm_lwp_create.tls, &ep)) != OK)
	return r;

  /* With one thread, a signal that is blocked waits in its slot.  From now on
   * that would make it a signal for this thread alone.
   */
  if (!HAS_THREADS(owner)) {
	owner->mp_gsigpending = owner->mp_sigpending;
	owner->mp_gksigpending = owner->mp_ksigpending;
	(void) sigemptyset(&owner->mp_sigpending);
	(void) sigemptyset(&owner->mp_ksigpending);
  }

  /* From here on it exists, and does not run before SCHED has it. */
  owner->mp_nextlid = lid;
  owner->mp_nlwps++;
  owner->mp_nlive++;
  procs_in_use++;

  rmc = &mproc[slot];
  *rmc = *mp;		/* credentials, signal mask, pointer to mp_sigact */
  rmc->mp_flags = IN_USE | LWP_THREAD | (mp->mp_flags & TAINTED);
  if (m_in.m_lc_pm_lwp_create.flags & PM_LWP_DETACHED)
	rmc->mp_flags |= LWP_NOJOIN;
  rmc->mp_endpoint = ep;
  rmc->mp_forker = mp->mp_endpoint;
  rmc->mp_owner = owner - mproc;
  rmc->mp_lid = lid;
  rmc->mp_nextlid = 0;
  rmc->mp_nlwps = rmc->mp_nlive = 0;
  rmc->mp_eventsub = NO_EVENTSUB;
  rmc->mp_tracer = NO_TRACER;
  rmc->mp_trace_flags = 0;
  rmc->mp_scheduler = owner->mp_scheduler;
  rmc->mp_fgpgrp = 0;
  rmc->mp_child_utime = rmc->mp_child_stime = 0;
  for (i = 0; i < NR_ITIMERS; i++)
	rmc->mp_interval[i] = 0;
  init_timer(&rmc->mp_timer);
  rmc->mp_started = getticks();
  (void) sigemptyset(&rmc->mp_sigpending);
  (void) sigemptyset(&rmc->mp_ksigpending);
  (void) sigemptyset(&rmc->mp_sigtrace);
  (void) sigemptyset(&rmc->mp_gsigpending);
  (void) sigemptyset(&rmc->mp_gksigpending);

  memset(&m, 0, sizeof(m));
  m.m_type = VFS_PM_THREAD;
  m.VFS_PM_ENDPT = rmc->mp_endpoint;
  m.VFS_PM_PENDPT = mp->mp_endpoint;
  tell_vfs(rmc, &m);

  /* The caller's process may have been stopped with this very call on its
   * way.  Then the thread starts out stopped as well.
   */
  if (owner->mp_flags & JOB_STOPPED) {
	lwp_stop(rmc);
	rmc->mp_flags |= JOB_STOPPED;
  }

  /* VFS's reply starts the thread and answers the caller. */
  return SUSPEND;
}

/*===========================================================================*
 *				do_lwp_self				     *
 *===========================================================================*/
int
do_lwp_self(void)
{
  mp->mp_reply.m_pm_lc_lwp.lid = mp->mp_lid;
  return OK;
}

/*===========================================================================*
 *				do_lwp_exit				     *
 *===========================================================================*/
int
do_lwp_exit(void)
{
/* The calling thread is done.  With the last one the process exits. */
  struct mproc *owner = PROC_OF(mp);

  if (mp->mp_flags & PRIV_PROC)
	return EPERM;

  if (mp != owner) {
	lwp_exit(mp);
  } else if (owner->mp_nlive == 0) {
	exit_proc(owner, 0, FALSE /*dump_core*/);
  } else {
	/* The main thread, before others: its slot is the process, and stays.
	 * It is waiting for an answer that will never come; no signal will
	 * be sent its way either, as LWP_GONE() is true of it.
	 */
	mp->mp_flags |= LWP_DYING;
	lwp_recheck(owner);
  }
  return SUSPEND;
}

/*===========================================================================*
 *				lwp_waitable				     *
 *===========================================================================*/
static int
lwp_waitable(struct mproc *rmp, int lid, int collect)
{
/* What should an _lwp_wait() of thread 'rmp' for 'lid' return?  SUSPEND if it
 * has to wait.  A thread that has ended is collected if the caller says so.
 */
  struct mproc *t, *owner = PROC_OF(rmp);
  int found = FALSE;

  FOR_EACH_LWP(t, owner) {
	if (t == rmp || (t->mp_flags & LWP_NOJOIN) ||
	    (lid != 0 && t->mp_lid != lid))
		continue;

	/* The main thread is waited for like any other, but its slot cannot
	 * go: it can only be collected once.
	 */
	if ((t->mp_flags & LWP_ZOMBIE) ||
	    (t == owner && (t->mp_flags & LWP_DYING))) {
		rmp->mp_reply.m_pm_lc_lwp.lid = t->mp_lid;
		if (collect) {
			if (t == owner)
				t->mp_flags |= LWP_NOJOIN;
			else
				lwp_free(t);
		}
		return OK;
	}
	found = TRUE;
  }
  return found ? SUSPEND : ESRCH;
}

/*===========================================================================*
 *				do_lwp_wait				     *
 *===========================================================================*/
int
do_lwp_wait(void)
{
/* Wait for one thread of the process, or for any, to end. */
  int r, lid = m_in.m_lc_pm_lwp.lid;

  if (lid < 0)
	return EINVAL;
  if (lid == mp->mp_lid)
	return EDEADLK;

  if ((r = lwp_waitable(mp, lid, TRUE /*collect*/)) != SUSPEND) {
	if (r == OK)
		lwp_recheck(PROC_OF(mp));
	return r;
  }

  mp->mp_flags |= LWP_WAITING;
  mp->mp_wlid = lid;
  return SUSPEND;
}

/*===========================================================================*
 *				lwp_recheck				     *
 *===========================================================================*/
static void
lwp_recheck(struct mproc *owner)
{
/* A thread has ended, or is not to be waited for any more.  Tell those that
 * are waiting, if that is an answer for them.
 */
  struct mproc *t;
  int r, again;

  do {
	again = FALSE;
	FOR_EACH_LWP(t, owner) {
		if (LWP_GONE(t) || !(t->mp_flags & LWP_WAITING))
			continue;
		if ((r = lwp_waitable(t, t->mp_wlid, TRUE)) == SUSPEND)
			continue;
		t->mp_flags &= ~LWP_WAITING;
		reply(t - mproc, r);
		if (r == OK)
			again = TRUE;	/* one thread less */
	}
  } while (again);
}

/*===========================================================================*
 *				do_lwp_detach				     *
 *===========================================================================*/
int
do_lwp_detach(void)
{
  struct mproc *t, *owner = PROC_OF(mp);

  if ((t = find_lwp(owner, m_in.m_lc_pm_lwp.lid)) == NULL)
	return ESRCH;
  if (t->mp_flags & LWP_NOJOIN)
	return EINVAL;

  if (t->mp_flags & LWP_ZOMBIE)
	lwp_free(t);
  else
	t->mp_flags |= LWP_NOJOIN;

  lwp_recheck(owner);
  return OK;
}

/*===========================================================================*
 *				do_lwp_kill				     *
 *===========================================================================*/
int
do_lwp_kill(void)
{
/* A signal for one thread.  If it is one that ends or stops, it does that to
 * the whole process, as any signal.
 */
  struct mproc *t;
  int signo = m_in.m_lc_pm_lwp.sig;

  if (signo < 0 || signo >= _NSIG)
	return EINVAL;
  if ((t = find_lwp(PROC_OF(mp), m_in.m_lc_pm_lwp.lid)) == NULL ||
      LWP_GONE(t))
	return ESRCH;
  if (signo == 0)
	return OK;

  sig_lwp(t, signo, TRUE /*trace*/, FALSE /*ksig*/);

  return LWP_GONE(mp) ? SUSPEND : OK;
}

/*===========================================================================*
 *				lwp_stop				     *
 *===========================================================================*/
static void
lwp_stop(struct mproc *rmp)
{
/* Stop a thread for good, whatever it is doing. */
  int r;

  if (rmp->mp_flags & PROC_STOPPED)
	return;
  if ((r = sys_stop(rmp->mp_endpoint)) != OK)
	panic("sys_stop failed: %d", r);
  rmp->mp_flags |= PROC_STOPPED;
  rmp->mp_flags &= ~DELAY_CALL;		/* no more news of that matters */
}

/*===========================================================================*
 *				lwp_exit				     *
 *===========================================================================*/
void
lwp_exit(struct mproc *rmp)
{
/* End a thread that is not the main one. */
  message m;
  int r;

  assert(rmp->mp_flags & LWP_THREAD);

  if (rmp->mp_flags & EXITING)
	return;

  lwp_stop(rmp);

  if (rmp->mp_flags & (VFS_CALL | EVENT_CALL)) {
	rmp->mp_flags |= LWP_DYING;	/* restart_sigs() comes back here */
	return;
  }

  if ((r = vm_willexit(rmp->mp_endpoint)) != OK)
	panic("lwp_exit: vm_willexit failed: %d", r);

  memset(&m, 0, sizeof(m));
  m.m_type = VFS_PM_EXIT;
  m.VFS_PM_ENDPT = rmp->mp_endpoint;
  tell_vfs(rmp, &m);

  rmp->mp_flags &= (IN_USE | VFS_CALL | PROC_STOPPED | LWP_THREAD |
	LWP_NOJOIN);
  rmp->mp_flags |= EXITING;
}

/*===========================================================================*
 *				lwp_gone				     *
 *===========================================================================*/
void
lwp_gone(struct mproc *rmp)
{
/* Nobody but the kernel and VM knows the thread any more; they are next.  What
 * remains is its id, for the one that waits for it.
 */
  struct mproc *owner = PROC_OF(rmp);
  int r;

  if ((r = sys_clear(rmp->mp_endpoint)) != OK)
	panic("lwp_gone: sys_clear failed: %d", r);
  if ((r = vm_exit(rmp->mp_endpoint)) != OK)
	panic("lwp_gone: vm_exit failed: %d", r);

  owner->mp_nlive--;
  if ((rmp->mp_flags & LWP_NOJOIN) ||
      (owner->mp_flags & (GROUP_EXIT | EXEC_WAIT))) {
	lwp_free(rmp);
  } else {
	rmp->mp_flags |= LWP_ZOMBIE;
	lwp_recheck(owner);
  }

  lwp_proceed(owner);
}

/*===========================================================================*
 *				lwp_free				     *
 *===========================================================================*/
static void
lwp_free(struct mproc *rmp)
{
/* The slot of a thread that has ended is free. */

  PROC_OF(rmp)->mp_nlwps--;

  rmp->mp_pid = 0;
  rmp->mp_procgrp = 0;
  rmp->mp_session = 0;
  rmp->mp_flags = 0;
  rmp->mp_owner = rmp - mproc;
  procs_in_use--;
}

/*===========================================================================*
 *				lwp_kill_others				     *
 *===========================================================================*/
static void
lwp_kill_others(struct mproc *owner)
{
/* End every thread but the main one, and forget those that have ended. */
  struct mproc *t;

  FOR_EACH_LWP(t, owner) {
	if (t == owner)
		continue;
	if (t->mp_flags & LWP_ZOMBIE)
		lwp_free(t);
	else
		lwp_exit(t);
  }
}

/*===========================================================================*
 *				lwp_exit_proc				     *
 *===========================================================================*/
void
lwp_exit_proc(struct mproc *owner, int exit_status, int dump_core)
{
/* A process that has or had threads exits.  From here on LWP_GONE() is true of
 * every one of them: they get no signals, and what they still ask is dropped.
 */

  if (owner->mp_flags & GROUP_EXIT)
	return;			/* the first one says how it ends */

  owner->mp_exitstatus = (char) exit_status;
  owner->mp_dumpcore = dump_core;
  owner->mp_flags |= GROUP_EXIT;
  owner->mp_flags &= ~(EXEC_WAIT | WAITING | LWP_WAITING | SIGSUSPENDED);

  lwp_stop(owner);
  lwp_kill_others(owner);
  lwp_proceed(owner);
}

/*===========================================================================*
 *				lwp_exec				     *
 *===========================================================================*/
void
lwp_exec(struct mproc *owner)
{
/* VFS has found the file for an exec by the main thread, and the other threads
 * in its way.  They end here; an exec that fails before this point has left
 * them alone.
 */

  if (!(owner->mp_flags & GROUP_EXIT)) {
	owner->mp_flags |= EXEC_WAIT;
	lwp_kill_others(owner);
  }
  lwp_proceed(owner);
}

/*===========================================================================*
 *				lwp_proceed				     *
 *===========================================================================*/
void
lwp_proceed(struct mproc *owner)
{
/* Did the process put something off until its other threads were gone, and are
 * they?
 */

  if (owner->mp_nlive > 0 || (owner->mp_flags & (VFS_CALL | EVENT_CALL)))
	return;

  if (owner->mp_flags & GROUP_EXIT) {
	owner->mp_flags &= ~(GROUP_EXIT | LWP_DYING);
	exit_proc(owner, owner->mp_exitstatus, owner->mp_dumpcore);
  } else if (owner->mp_flags & EXEC_WAIT) {
	owner->mp_flags &= ~EXEC_WAIT;
	exec_again(owner);
  } else if (owner->mp_flags & LWP_DYING) {
	/* The main thread left before the others, and now they have, too. */
	exit_proc(owner, 0, FALSE /*dump_core*/);
  }
}
