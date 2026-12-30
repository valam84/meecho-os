# Makefile for arch-dependent framebuffer code: a PC's screen, as its
# firmware left it.
.include <bsd.own.mk>

HERE=${.CURDIR}/arch/${MACHINE_ARCH}
.PATH:  ${HERE}

SRCS +=	fb_arch.c
