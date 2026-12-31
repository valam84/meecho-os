# winrun: 64-bit Windows console programs as ordinary processes (winrun.h).

PROG=	winrun
SRCS=	main.c pe.c text.c path.c error.c handle.c find.c \
	k32_file.c k32_proc.c k32_con.c k32_sync.c k32_mem.c k32_nls.c \
	thread.c lock.c \
	printf.c stdio.c crt.c math.c other.c asm.S

CPPFLAGS+=	-D_NETBSD_SOURCE
# Half of every signature is there for Windows' sake and not used.
COPTS+=		-Wno-unused-parameter
# Formats a Windows program brought along are not known here.
COPTS.printf.c+=	-Wno-format-nonliteral

# Static, whatever the rest of the tree is, and at 512 MB: Windows programs
# without relocations have to be at 4 MB, where this one would be otherwise.
LDSTATIC=	-static
LDFLAGS+=	-Wl,-Ttext-segment=0x20000000

LDADD+=	-lm -lpthread
DPADD+=	${LIBM} ${LIBPTHREAD}

WARNS?=	3

.include <bsd.prog.mk>
