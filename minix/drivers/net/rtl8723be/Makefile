.include <bsd.own.mk>

.if ${MACHINE_ARCH} != "x86_64"
.error "rtl8723be requires x86_64"
.endif

PROG=	rtl8723be
SRCS=	service.c device.c radio.c station.c ccmp.c wcn_mlme.c wcn_wpa.c
WCN=	${.CURDIR}/../wcn
.PATH:	${WCN}
CPPFLAGS+=	-I${WCN}

FILES=	${PROG}.conf
FILESNAME=	${PROG}
FILESDIR=	/etc/system.conf.d

# libcrypto and the file interface need full libc.
SERVICE_FP=	yes
DPADD+=	${LIBNETDRIVER} ${LIBCRYPTO} ${LIBSYS} ${LIBC}
LDADD+=	-lnetdriver -lcrypto -lsys -lc
WARNS?=	5

.include <minix.service.mk>
