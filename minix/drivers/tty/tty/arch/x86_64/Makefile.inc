# Makefile for arch-dependent TTY code
.include <bsd.own.mk>

# The console line, its 8250 and the keyboard behind the input server are the
# aarch64 port's; what a PC has of its own is where the UART is.
.PATH:	${.CURDIR}/arch/${MACHINE_ARCH} ${.CURDIR}/arch/aarch64
CPPFLAGS+=	-I${.CURDIR}/arch/aarch64

SRCS +=	console.c keyboard.c rs232.c uart_pc.c ns8250.c
