# Makefile for arch-dependent readclock code
.include <bsd.own.mk>

# The CMOS clock is the PC's, whatever the width of its registers.
.PATH:	${.CURDIR}/arch/i386

SRCS += arch_readclock.c
