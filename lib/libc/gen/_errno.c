/*	$NetBSD: _errno.c,v 1.13 2008/04/28 20:22:59 martin Exp $	*/

/*-
 * Copyright (c) 1996 The NetBSD Foundation, Inc.
 * All rights reserved.
 *
 * This code is derived from software contributed to The NetBSD Foundation
 * by J.T. Conklin.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE NETBSD FOUNDATION, INC. AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
 * TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE FOUNDATION OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

#include <sys/cdefs.h>
#if defined(LIBC_SCCS) && !defined(lint)
__RCSID("$NetBSD: _errno.c,v 1.13 2008/04/28 20:22:59 martin Exp $");
#endif /* LIBC_SCCS and not lint */

#include "reentrant.h"
#include <errno.h>
#include <stdlib.h>

#undef errno
extern int errno;

#if defined(__minix) && !defined(_LIBMINC) && \
    (defined(__x86_64__) || defined(__aarch64__))
#define LWP_ERRNO	/* there are threads, but not in the services */
#include <sys/tls.h>
#include <lwp.h>
#include "lwp_private.h"
#endif

int *
__errno(void)
{
#if defined(_REENTRANT) && !defined(LWP_ERRNO)
	if (__isthreaded == 0)
		return &errno;

	return thr_errno();
#else
#ifdef LWP_ERRNO
	struct tls_tcb *tcb;

	/*
	 * The first thread keeps the variable, as part of the program was
	 * running before there was another.
	 */
	if (__predict_false(__lwp_multi)) {
		tcb = _lwp_getprivate();
		if ((void *)tcb != __lwp_main_tcb)
			return (int *)&tcb->tcb_pthread;
	}
#endif
	return &errno;
#endif
}
