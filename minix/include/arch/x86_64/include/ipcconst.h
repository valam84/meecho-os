#ifndef _AMD64_IPCCONST_H_
#define _AMD64_IPCCONST_H_

/*
 * How a process enters the kernel: the SYSCALL instruction, which every
 * x86-64 processor has and which costs a fraction of an interrupt gate.
 *
 *	rax	what is asked: an IPC call number (SEND, RECEIVE, ...) or one
 *		of the numbers below; the result comes back here
 *	rdi	source/destination endpoint, or the only argument
 *	rsi	message pointer
 *	rdx	the IPC status comes back here
 *
 * SYSCALL itself destroys rcx and r11.  The kernel changes rax and rdx and
 * restores everything else from the frame it saved on entry.
 *
 * These two are not IPC call numbers and never can be: IPCNO_HIGHEST is 16
 * and <minix/ipcconst.h> says so.
 */
#define KERVEC_INTR 32	/* kernel call; rdi = message */
#define IPCVEC_INTR 33	/* the kernel's own name for "an IPC call" */

/*
 * Set the FS segment base of the caller, through which thread-local storage
 * is found.  Writing it from user mode takes FSGSBASE, which processors
 * before Ivy Bridge do not have.
 */
#define SETFSBASE_INTR 34	/* rdi = new base */

/*
 * The same for GS, which nothing in this system uses and Windows programs
 * cannot start without: their thread environment block is found through it.
 * Reading it back tells more than the caller knows, because loading a
 * selector into GS replaces the base.  Programs say sysarch(2).
 */
#define SETGSBASE_INTR 35	/* rdi = new base */
#define GETGSBASE_INTR 36	/* the base comes back in rax */

#define IPC_STATUS_REG		dx

#endif  /* _AMD64_IPCCONST_H_ */
