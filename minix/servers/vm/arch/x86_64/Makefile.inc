.include <bsd.own.mk>

#Arch-specific sources
.PATH: ${.CURDIR}/arch/${MACHINE_ARCH}

# There are none: pagetable.h is the whole of the architecture layer.
