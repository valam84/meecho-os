/* Threads of the kernel, with the interface NetBSD has for them.  This is what
 * a thread library is made on, not one itself: malloc(3) and stdio(3) know
 * nothing of these threads, so two of them must not be in there at once.
 *
 * errno is every thread's own.  libc is also inside ld.elf_so and cannot have
 * thread-local variables, so it is kept where a thread library would have a
 * pointer to its own data of the thread: tcb_pthread, right behind the thread
 * pointer (__errno() in lib/libc/gen/_errno.c).
 */
#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <sys/lwp.h>
#include <sys/tls.h>
#include <lwp.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>

#include "lwp_private.h"

#if defined(__x86_64__)
#define UC_ARG(uc)	((uc)->uc_mcontext.__gregs[_REG_RDI])
#define UC_PC(uc)	((uc)->uc_mcontext.__gregs[_REG_RIP])
#define UC_SP(uc)	((uc)->uc_mcontext.__gregs[_REG_RSP])
#define UC_TLS(uc)	((uc)->uc_mcontext._mc_tlsbase)
#define RET_SLOT	8	/* a function starts right below 16 bytes */
#elif defined(__aarch64__)
#define UC_ARG(uc)	((uc)->uc_mcontext.__gregs[_REG_X0])
#define UC_PC(uc)	((uc)->uc_mcontext.__gregs[_REG_PC])
#define UC_SP(uc)	((uc)->uc_mcontext.__gregs[_REG_SP])
#define UC_TLS(uc)	((uc)->uc_mcontext.__gregs[_REG_TPIDR])
#define RET_SLOT	0
#endif

static int
lwp_call(int call, lwpid_t lid, int sig, message *m)
{

	memset(m, 0, sizeof(*m));
	m->m_lc_pm_lwp.lid = lid;
	m->m_lc_pm_lwp.sig = sig;
	return _syscall(PM_PROC_NR, call, m);
}

#ifdef UC_ARG

/* Set once and before there is a second thread. */
int __lwp_multi;
void *__lwp_main_tcb;

/* What a new thread finds on top of its stack. */
struct lwp_start {
	void	(*func)(void *);
	void	*arg;
	struct tls_tcb tcb;	/* for one that was given none */
};

/*
 * Where a thread starts.  One whose function returns has ended.
 */
static void
lwp_start(void *arg)
{
	struct lwp_start *ls = arg;

	ls->func(ls->arg);
	(void)_lwp_exit();
}

/*
 * Start a thread that a context describes: the function, its argument, the
 * stack and the thread pointer, as from _lwp_makecontext(3).  Nothing else of
 * the context counts: the signal mask is that of the caller, and the floating
 * point control words are the default ones.
 */
int
_lwp_create(const ucontext_t *uc, unsigned long flags, lwpid_t *new_lwp)
{
	struct lwp_start *ls;
	message m;
	void *tls;
	int r;

	if (flags & ~(unsigned long)LWP_DETACHED) {
		errno = EINVAL;		/* LWP_SUSPENDED: not supported */
		return -1;
	}

	if (!__lwp_multi) {
		__lwp_main_tcb = _lwp_getprivate();
		__lwp_multi = 1;
	}

	ls = (struct lwp_start *)((UC_SP(uc) - sizeof(*ls)) & ~(vir_bytes)15);
	memset(ls, 0, sizeof(*ls));
	ls->func = (void (*)(void *))UC_PC(uc);
	ls->arg = (void *)UC_ARG(uc);
	if ((tls = (void *)UC_TLS(uc)) == NULL) {
		tls = &ls->tcb;
#ifdef __HAVE_TLS_VARIANT_II
		ls->tcb.tcb_self = tls;
#endif
	}

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_lwp_create.pc = (vir_bytes)lwp_start;
	m.m_lc_pm_lwp_create.sp = (vir_bytes)ls - RET_SLOT;
	m.m_lc_pm_lwp_create.arg = (vir_bytes)ls;
	m.m_lc_pm_lwp_create.tls = (vir_bytes)tls;
	if (flags & LWP_DETACHED)
		m.m_lc_pm_lwp_create.flags = PM_LWP_DETACHED;

	if ((r = _syscall(PM_PROC_NR, PM_LWP_CREATE, &m)) < 0)
		return -1;
	if (new_lwp != NULL)
		*new_lwp = m.m_pm_lc_lwp.lid;
	return 0;
}

#else /* !UC_ARG */

int
_lwp_create(const ucontext_t *uc, unsigned long flags, lwpid_t *new_lwp)
{

	errno = ENOSYS;
	return -1;
}

#endif /* !UC_ARG */

int
_lwp_exit(void)
{
	message m;

	/* There is no answer, unless it cannot be done. */
	return lwp_call(PM_LWP_EXIT, 0, 0, &m);
}

lwpid_t
_lwp_self(void)
{
	message m;

	if (lwp_call(PM_LWP_SELF, 0, 0, &m) < 0)
		return -1;
	return m.m_pm_lc_lwp.lid;
}

int
_lwp_wait(lwpid_t lid, lwpid_t *departed)
{
	message m;

	if (lwp_call(PM_LWP_WAIT, lid, 0, &m) < 0)
		return -1;
	if (departed != NULL)
		*departed = m.m_pm_lc_lwp.lid;
	return 0;
}

int
_lwp_detach(lwpid_t lid)
{
	message m;

	return lwp_call(PM_LWP_DETACH, lid, 0, &m) < 0 ? -1 : 0;
}

int
_lwp_kill(lwpid_t lid, int sig)
{
	message m;

	return lwp_call(PM_LWP_KILL, lid, sig, &m) < 0 ? -1 : 0;
}
