/* Which errno is the running thread's: _errno.c, and lwp.c in
 * minix/lib/libc/sys, which starts threads.
 */
#ifndef _LWP_PRIVATE_H_
#define _LWP_PRIVATE_H_

__BEGIN_DECLS
extern int __lwp_multi __dso_hidden;	/* there is or was a second thread */
extern void *__lwp_main_tcb __dso_hidden; /* thread pointer of the first one */
__END_DECLS

#endif /* !_LWP_PRIVATE_H_ */
