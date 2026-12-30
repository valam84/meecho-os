C_HERE=${NETBSDSRCDIR}/minix/lib/libc/arch/${ARCHSUBDIR}
.PATH: ${C_HERE}

SRCS+=	_cpufeature.c	\
	_cpuid.c	\
	get_bp.S	\
	read_tsc.c
