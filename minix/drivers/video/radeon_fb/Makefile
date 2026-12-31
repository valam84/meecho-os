# The screen of AMD's Trinity and Richland graphics: the frame buffer driver
# (../fb) with this card (../radeon) in place of the firmware's frame.
PROG=	radeon_fb
SRCS=	radeon_fb.c

RADEON=	${.CURDIR}/../radeon
.PATH:	${RADEON}
SRCS+=	radeon_pci.c radeon_probe.c radeon_mode.c radeon_flip.c \
	radeon_show.c radeon_dma.c radeon_irq.c
CPPFLAGS+= -I${RADEON}

FB=	${.CURDIR}/../fb
.PATH:	${FB}
SRCS+=	fb_edid.c fb.c fbcon.c
CPPFLAGS+= -I${FB}

.PATH: ${NETBSDSRCDIR}/sys/dev/videomode
SRCS+=	edid.c pickmode.c videomode.c vesagtf.c
CPPFLAGS+= -I${NETBSDSRCDIR}/sys

STYLEDIR=	${NETBSDSRCDIR}/minix/share/style
style.h: ${STYLEDIR}/palette ${STYLEDIR}/style.awk
	${_MKTARGET_CREATE}
	${TOOL_AWK} -v out=c -f ${STYLEDIR}/style.awk ${STYLEDIR}/palette \
	    > ${.TARGET}.tmp && mv ${.TARGET}.tmp ${.TARGET}
DPSRCS+=	style.h
CLEANFILES+=	style.h style.h.tmp
CPPFLAGS+=	-I.

FILES=	${PROG}.conf
FILESNAME=${PROG}
FILESDIR= /etc/system.conf.d

DPADD+=	${LIBOSK} ${LIBCHARDRIVER} ${LIBSYS}
LDADD+=	-losk -lchardriver -lsys

.include <minix.service.mk>
