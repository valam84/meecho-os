# POSIX threads over the kernel's (lwp.h, sys/futex.h).
#
# All of it is one object: libc has weak functions that take no locks
# (lib/libc/thread-stub), and a statically linked program must get every one of
# the real ones as soon as it can start a thread.

.include <bsd.own.mk>

USE_SHLIBDIR=	yes
WARNS?=		5

LIB=		pthread
SRCS=		pthread_all.c

CPPFLAGS+=	-I${.CURDIR} -D_REENTRANT

COPTS.pthread_all.c+=	-Wno-format-nonliteral	# pthread_setname_np(3)

.include <bsd.lib.mk>
