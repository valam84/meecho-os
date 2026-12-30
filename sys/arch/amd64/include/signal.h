/*	$NetBSD: signal.h,v 1.12 2013/01/02 19:40:23 dsl Exp $	*/

/*
 * Copyright (c) 1982, 1986, 1989, 1991 Regents of the University of California.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of the University nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE REGENTS AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE REGENTS OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 *
 *	@(#)signal.h	7.16 (Berkeley) 3/17/91
 */

#ifndef _AMD64_SIGNAL_H_
#define _AMD64_SIGNAL_H_

#ifdef __x86_64__

#include <sys/featuretest.h>

typedef int sig_atomic_t;

#if defined(_NETBSD_SOURCE)
/*
 * Get the "code" values
 */
#include <machine/trap.h>
#include <machine/mcontext.h>

#if defined(__minix)
#if defined(_LIBMINC) || !defined(_STANDALONE)
#include <machine/fpu.h>
#endif

#if !defined(_LOCORE)
/*
 * Information pushed on the stack when a signal is delivered.  NetBSD/amd64
 * went to siginfo and has no struct sigcontext, so this is MINIX's own.  The
 * registers are laid out as struct stackframe_s in <machine/stackframe.h>,
 * so that the kernel can copy the whole block in either direction.
 */
struct sigcontext {
	int		sc_onstack;	/* sigstack state to restore */
	int		__sc_mask13;	/* signal mask to restore (old style) */

	__uint64_t	sc_r15;
	__uint64_t	sc_r14;
	__uint64_t	sc_r13;
	__uint64_t	sc_r12;
	__uint64_t	sc_rbp;
	__uint64_t	sc_rbx;
	__uint64_t	sc_r11;
	__uint64_t	sc_r10;
	__uint64_t	sc_r9;
	__uint64_t	sc_r8;
	__uint64_t	sc_rax;
	__uint64_t	sc_rcx;
	__uint64_t	sc_rdx;
	__uint64_t	sc_rsi;
	__uint64_t	sc_rdi;
	__uint64_t	sc_trapno;
	__uint64_t	sc_err;
	__uint64_t	sc_rip;
	__uint64_t	sc_cs;
	__uint64_t	sc_rflags;
	__uint64_t	sc_rsp;
	__uint64_t	sc_ss;

	sigset_t	sc_mask;	/* signal mask to restore (new style) */
#if defined(_LIBMINC) || !defined(_STANDALONE)
	struct fpu_state sc_fpu_state __aligned(16);
					/* valid when MF_FPU_INITIALIZED */
#endif
#define SC_MAGIC	0xc0ffee4
	int		sc_magic;
	int		sc_flags;
	int		trap_style;
};

__BEGIN_DECLS
int sigreturn(struct sigcontext *_scp);
__END_DECLS
#endif /* !_LOCORE */
#endif /* defined(__minix) */

#ifdef _KERNEL_OPT
#include "opt_compat_netbsd.h"
#include "opt_compat_netbsd32.h"
#endif

#endif	/* _NETBSD_SOURCE */

#else	/*	__x86_64__	*/

#include <i386/signal.h>

#endif	/*	__x86_64__	*/

#endif	/* !_AMD64_SIGNAL_H_ */
