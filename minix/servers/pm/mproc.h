/* This table has one slot per process.  It contains all the process management
 * information for each process.  Among other things, it defines the text, data
 * and stack segments, uids and gids, and various flags.  The kernel and file
 * systems have tables that are also indexed by process, with the contents
 * of corresponding slots referring to the same process in all three.
 */
#include <limits.h>
#include <minix/timers.h>
#include <signal.h>

#include <sys/cdefs.h>

/* Needs to be included here, for 'ps' etc */
#include "const.h"

/*
 * The per-process sigaction structures are stored outside of the mproc table,
 * so that the MIB service can avoid pulling them in, as they account for
 * roughly 80% of the per-process state.
 */
typedef struct sigaction ixfer_sigaction;
EXTERN ixfer_sigaction mpsigact[NR_PROCS][_NSIG];

EXTERN struct mproc {
  char mp_exitstatus;		/* storage for status when process exits */
  char mp_sigstatus;		/* storage for signal # for killed procs */
  char mp_eventsub;		/* process event subscriber, or NO_EVENTSUB */
  char mp_stopsig;		/* signal that stopped it, while JOB_STOPPED */
  pid_t mp_pid;			/* process id */
  endpoint_t mp_endpoint;	/* kernel endpoint id */
  pid_t mp_procgrp;		/* pid of process group (used for signals) */
  pid_t mp_wpid;		/* pid this process is waiting for */
  pid_t mp_session;		/* session id: pid of the session leader */
  vir_bytes mp_waddr;		/* struct rusage address while waiting */
  int mp_parent;		/* index of parent process */
  endpoint_t mp_forker;		/* of a new child: the caller of fork(2) */
  int mp_tracer;		/* index of tracer process, or NO_TRACER */

  /* Child user and system times. Accounting done on child exit. */
  clock_t mp_child_utime;	/* cumulative user time of children */
  clock_t mp_child_stime;	/* cumulative sys time of children */

  /* Real, effective, and saved user and group IDs. */
  uid_t mp_realuid;		/* process' real uid */
  uid_t mp_effuid;		/* process' effective uid */
  uid_t mp_svuid;		/* process' saved uid */
  gid_t mp_realgid;		/* process' real gid */
  gid_t mp_effgid;		/* process' effective gid */
  gid_t mp_svgid;		/* process' saved gid */

  /* Supplemental groups. */
  int mp_ngroups;		/* number of supplemental groups */
  gid_t mp_sgroups[NGROUPS_MAX];/* process' supplemental groups */

  /* Signal handling information. */
  sigset_t mp_ignore;		/* 1 means ignore the signal, 0 means don't */
  sigset_t mp_catch;		/* 1 means catch the signal, 0 means don't */
  sigset_t mp_sigmask;		/* signals to be blocked */
  sigset_t mp_sigmask2;		/* saved copy of mp_sigmask */
  sigset_t mp_sigpending;	/* pending signals to be handled */
  sigset_t mp_ksigpending;	/* bitmap for pending signals from the kernel */
  sigset_t mp_sigtrace;		/* signals to hand to tracer first */
  ixfer_sigaction *mp_sigact;	/* as in sigaction(2), pointer into mpsigact */
  vir_bytes mp_sigreturn; 	/* address of C library __sigreturn function */
  minix_timer_t mp_timer;	/* watchdog timer for alarm(2), setitimer(2) */
  clock_t mp_interval[NR_ITIMERS];	/* setitimer(2) repetition intervals */
  clock_t mp_started;		/* when the process was started, for ps(1) */

  unsigned mp_flags;		/* flag bits */
  unsigned mp_trace_flags;	/* trace options */

  /* Of a session leader whose session has a controlling terminal: the
   * terminal's foreground process group, 0 for none.  The terminal driver
   * asks PM for it (PM_JOBCTL) rather than keeping it, because every
   * question about it is a question about process groups.
   */
  pid_t mp_fgpgrp;
  message mp_reply;		/* reply message to be sent to one */

  /* Process execution frame. Both fields are used by procfs. */
  vir_bytes mp_frame_addr;	/* ptr to proc's initial stack arguments */
  size_t mp_frame_len;		/* size of proc's initial stack arguments */

  /* Scheduling priority. */
  signed int mp_nice;		/* nice is PRIO_MIN..PRIO_MAX, standard 0. */

  /* User space scheduling */
  endpoint_t mp_scheduler;	/* scheduler endpoint id */

  char mp_name[PROC_NAME_LEN];	/* process name */

  /* Threads (thread.c).  Each has a slot of its own; the slot of the main
   * thread is the process, and has what the process has one of.
   */
  int mp_owner;			/* index of the process; itself, if it is one */
  int mp_lid;			/* thread id, unique within the process */
  int mp_wlid;			/* LWP_WAITING: for whom, 0 for any */
  /* Of a process only. */
  int mp_nextlid;		/* the last thread id given out */
  int mp_nlwps;			/* threads besides the main one, with a slot */
  int mp_nlive;			/* those of them that are not yet gone */
  int mp_dumpcore;		/* GROUP_EXIT: dump core at the end */
  sigset_t mp_gsigpending;	/* pending for whichever thread takes them */
  sigset_t mp_gksigpending;	/* those of them that the kernel sent */

  int mp_magic;			/* sanity check, MP_MAGIC */
} mproc[NR_PROCS];

/* Flag values */
#define IN_USE		0x00001	/* set when 'mproc' slot in use */
#define WAITING		0x00002	/* set by WAIT4 system call */
#define ZOMBIE		0x00004	/* waiting for parent to issue WAIT4 call */
#define PROC_STOPPED	0x00008	/* process is stopped in the kernel */
#define ALARM_ON	0x00010	/* set when SIGALRM timer started */
#define EXITING		0x00020	/* set by EXIT, process is now exiting */
#define TOLD_PARENT	0x00040	/* parent wait() completed, ZOMBIE off */
#define TRACE_STOPPED	0x00080	/* set if process stopped for tracing */
#define SIGSUSPENDED	0x00100	/* set by SIGSUSPEND system call */
#define VFS_CALL       	0x00400	/* set if waiting for VFS (normal calls) */
#define NEW_PARENT	0x00800	/* process's parent changed during VFS call */
#define UNPAUSED	0x01000	/* VFS has replied to unpause request */
#define PRIV_PROC	0x02000	/* system process, special privileges */
#define PARTIAL_EXEC	0x04000	/* process got a new map but no content */
#define TRACE_EXIT	0x08000	/* tracer is forcing this process to exit */
#define TRACE_ZOMBIE	0x10000	/* waiting for tracer to issue WAIT4 call */
#define DELAY_CALL	0x20000	/* waiting for call before sending signal */
#define TAINTED		0x40000 /* process is 'tainted' */
#define EVENT_CALL	0x80000	/* waiting for process event subscriber */
#define JOB_STOPPED	0x100000 /* stopped by a stop signal until SIGCONT */
#define JOB_STOPNEWS	0x200000 /* the stop is not yet reported by wait4 */
#define JOB_CONTNEWS	0x400000 /* the continue is not yet reported */
#define WAIT_UNTRACED	0x800000 /* WAITING, with WUNTRACED */
#define WAIT_CONTINUED	0x1000000 /* WAITING, with WCONTINUED */
#define EXEC_DONE	0x2000000 /* has exec()ed since fork: no setpgid() */

/* Flags of threads. */
#define LWP_THREAD	0x4000000 /* a thread, not a process of its own */
#define LWP_WAITING	0x8000000 /* in _lwp_wait() */
#define LWP_NOJOIN	0x10000000 /* nobody will wait for it */
#define LWP_ZOMBIE	0x20000000 /* gone, waiting for _lwp_wait() */
#define LWP_DYING	0x40000000 /* to exit once VFS lets go of it.  Of the
				 * main thread: it is gone, the process stays */

/* Flags of a process with threads, in mp_flags of its main thread. */
#define GROUP_EXIT	0x80000000U /* exits once its threads are gone */
#define EXEC_WAIT	0x00200	/* execs once its threads are gone */

#define PROC_OF(rmp)	(&mproc[(rmp)->mp_owner])	/* its process */
#define HAS_THREADS(rmp) \
	((rmp)->mp_nlwps > 0 || ((rmp)->mp_flags & LWP_DYING))

/* Is the thread past the point where it could run or be told anything? */
#define LWP_GONE(rmp) \
	(((rmp)->mp_flags & (IN_USE | EXITING | LWP_DYING)) != IN_USE || \
	 (PROC_OF(rmp)->mp_flags & GROUP_EXIT))

/* Every slot of a process, main thread first.  Without threads: that one. */
#define FOR_EACH_LWP(t, p) \
	for ((t) = (p); (t) != NULL; (t) = next_lwp((p), (t)))

#define MP_MAGIC	0xC0FFEE0
