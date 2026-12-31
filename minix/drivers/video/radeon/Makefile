# Makefile for the service of AMD's Trinity and Richland graphics (PCs)
PROG=	radeon
SRCS=	radeon.c radeon_pci.c radeon_probe.c radeon_flip.c radeon_dma.c radeon_irq.c

FILES=${PROG}.conf
FILESNAME=${PROG}
FILESDIR= /etc/system.conf.d

DPADD+=	${LIBSYS} ${LIBTIMERS}
LDADD+=	-lsys -ltimers

WARNS?=	5

.include <minix.service.mk>
