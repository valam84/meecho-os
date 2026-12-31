# Makefile for the NVMe driver
PROG=	nvme
SRCS=	nvme.c

DPADD+=	${LIBBLOCKDRIVER} ${LIBSYS} ${LIBMTHREAD} ${LIBTIMERS}
LDADD+=	-lblockdriver -lsys -lmthread -ltimers

.include <minix.service.mk>
