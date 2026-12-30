# Makefile for arch-dependent kernel code, x86_64.
.include <bsd.own.mk>

HERE=${.CURDIR}/arch/${MACHINE_ARCH}

# Distance between a physical address and the kernel-virtual address of the
# same byte, for the kernel image and for all of RAM alike: the first address
# of the upper half.  One number, handed to the compiler and to the linker,
# as on aarch64 and for the same reason - two copies could drift apart.
KERNEL_VA_OFFSET=	0xffff800000000000
CPPFLAGS+=	-DKERNEL_VA_OFFSET=${KERNEL_VA_OFFSET}UL
LDFLAGS+=	-Wl,--defsym=KERNEL_VA_OFFSET=${KERNEL_VA_OFFSET}

# Where the image is loaded: above the first megabyte, which is the
# firmware's, and on a 2 MiB boundary.
KERNEL_LINK_BASE=	0x200000
LDFLAGS+=	-Wl,--defsym=KERNEL_LINK_BASE=${KERNEL_LINK_BASE}

# The FP and SSE registers belong to whatever process ran last: nothing saves
# them on the way in, so the kernel must not touch them.
CFLAGS+=	-mgeneral-regs-only

# An interrupt taken in the kernel pushes its frame right below rsp, where
# the ABI lets a leaf function keep data.
CFLAGS+=	-mno-red-zone

# The kernel lives in the upper half but not in its top 2 GiB, which is the
# only place -mcmodel=kernel reaches.  RIP-relative code runs anywhere, and
# -fpie is how one asks for it; the link itself is an ordinary static one.
CFLAGS+=	-fpie -mcmodel=small
LDFLAGS+=	-no-pie -Wl,-z,max-page-size=4096 -Wl,-z,noexecstack

# Frame records, for util_stacktrace() in a panic.
CFLAGS+=	-fno-omit-frame-pointer

.PATH:	${HERE}

SRCS+=	head.S vectors.S usercopy.S io.S acpi.c \
	arch_system.c arch_clock.c arch_do_vmctl.c arch_reset.c \
	memory.c pg_utils.c pre_init.c protect.c trap.c exception.c \
	fpu.c i8259.c lapic.c serial.c fbcon.c fbcon_mb.c \
	do_iopenable.c do_readbios.c do_sdevio.c

.ifdef CONFIG_SMP
SRCS+=	arch_smp.c lockwd.c
.endif

# The kernel console's font; see the note in arch/aarch64/Makefile.inc.
CPPFLAGS.fbcon.c+=	-I${NETBSDSRCDIR}/sys/dev/wsfont

# A change in the link script alone has to relink the kernel.
DPADD+=	${.CURDIR}/arch/${MACHINE_ARCH}/kernel.lds
