#include <machine/asm.h>

/* Return the frame pointer. */
ENTRY(get_bp)
	movq	%rbp, %rax
	ret
END(get_bp)
