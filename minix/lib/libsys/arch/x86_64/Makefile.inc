# Makefile for arch-dependent libsys code
#
# The I/O port and firmware calls are the same messages i386 sends, so their
# stubs are taken from there; what differs is what this directory holds.
# getidle.c is left out: it computes in floating point, which the service
# libraries do not (minix/lib/Makefile.inc), and nothing calls it.
.include <bsd.own.mk>

HERE=${.CURDIR}/arch/${MACHINE_ARCH}
.PATH:  ${HERE} ${.CURDIR}/arch/i386

SRCS+=  \
	frclock_util.c \
	get_randomness.c \
	ser_putc.c \
	spin.c \
	sys_eniop.c \
	sys_in.c \
	sys_out.c \
	sys_readbios.c \
	sys_sdevio.c \
	sys_umap_remote.c \
	sys_vinb.c \
	sys_vinl.c \
	sys_vinw.c \
	sys_voutb.c \
	sys_voutl.c \
	sys_voutw.c \
	tsc_util.c \
	vbox.c

CPPFLAGS+=	-I${HERE}/../../
