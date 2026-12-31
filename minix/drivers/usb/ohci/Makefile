# Makefile for the OHCI host controller driver
PROG=	ohci
SRCS=	ohci.c ohci_hc.c

# Enumeration, hubs and the clients' protocol are xhci's; see ohci.h.
SRCS+=	xhci_mem.c xhci_dev.c xhci_tree.c xhci_urb.c
.PATH:	${.CURDIR}/../xhci
CPPFLAGS+=	-I${.CURDIR}/../xhci

FILES=${PROG}.conf
FILESNAME=${PROG}
FILESDIR= /etc/system.conf.d

DPADD+=	${LIBSYS}
LDADD+=	-lsys

WARNS?=	5

.include <minix.service.mk>
