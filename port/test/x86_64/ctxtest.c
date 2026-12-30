/*
 * ctxtest: what swapcontext() must carry on x86-64.
 *
 * The calls of the psABI keep rbx, rbp, r12..r15 and the control words of
 * the x87 unit and of SSE; libmthread switches threads with swapcontext()
 * and _UC_IGNFPU, so a context has to keep the integer ones whatever the
 * flags say. The other context here overwrites them all and switches back.
 * Also checked: makecontext() with more arguments than there are argument
 * registers, the stack alignment it starts a function with, and uc_link.
 */
#include <stdint.h>
#include <stdio.h>
#include <ucontext.h>

static ucontext_t main_ctx, other_ctx, args_ctx;
static char other_stack[16384] __attribute__((aligned(16)));
static char args_stack[16384 + 8] __attribute__((aligned(16)));
static int failures;
static volatile int step;

static void
check(const char *what, uint64_t got, uint64_t want)
{
	if (got == want) return;
	printf("ctxtest: %s: got %#llx, expected %#llx\n", what,
	    (unsigned long long)got, (unsigned long long)want);
	failures++;
}

static void
other(void)
{
	step = 1;
	__asm__ volatile("mov $0xdead, %%ebx; mov $0xdead, %%r12d;"
	    "mov $0xdead, %%r13d; mov $0xdead, %%r14d; mov $0xdead, %%r15d"
	    ::: "rbx", "r12", "r13", "r14", "r15");
	swapcontext(&other_ctx, &main_ctx);
	step = 3;
	/* returning goes to uc_link */
}

static void
many(int a, int b, int c, int d, int e, int f, int g, int h, int i)
{
	double x[2] __attribute__((aligned(16)));
	uintptr_t frame = (uintptr_t)__builtin_frame_address(0);

	check("args", a == 1 && b == 2 && c == 3 && d == 4 && e == 5 &&
	    f == 6 && g == 7 && h == 8 && i == 9, 1);
	check("alignment", frame & 15, 0);
	/* aborts by itself if the compiler's idea of the stack is wrong */
	__asm__ volatile("movaps %%xmm0, %0" : "=m"(x));
	step = 5;
}

int
main(void)
{
	uint64_t v[5];

	getcontext(&other_ctx);
	other_ctx.uc_stack.ss_sp = other_stack;
	other_ctx.uc_stack.ss_size = sizeof(other_stack);
	other_ctx.uc_link = &main_ctx;
	other_ctx.uc_flags |= _UC_IGNSIGM | _UC_IGNFPU;
	main_ctx.uc_flags |= _UC_IGNSIGM | _UC_IGNFPU;
	makecontext(&other_ctx, (void (*)(void))other, 0);

	__asm__ volatile(
	    "mov $0x1001, %%ebx; mov $0x1002, %%r12d; mov $0x1003, %%r13d;"
	    "mov $0x1004, %%r14d; mov $0x1005, %%r15d;"
	    "call swapcontext;"
	    "mov %%rbx, 0+%[v]; mov %%r12, 8+%[v]; mov %%r13, 16+%[v];"
	    "mov %%r14, 24+%[v]; mov %%r15, 32+%[v]"
	    : [v] "=m"(v)
	    : "D"(&main_ctx), "S"(&other_ctx)
	    : "rax", "rcx", "rdx", "r8", "r9", "r10", "r11", "rbx", "r12",
	      "r13", "r14", "r15", "memory", "cc");
	check("rbx", v[0], 0x1001);
	check("r12", v[1], 0x1002);
	check("r13", v[2], 0x1003);
	check("r14", v[3], 0x1004);
	check("r15", v[4], 0x1005);
	check("step", step, 1);

	swapcontext(&main_ctx, &other_ctx);	/* finishes, uc_link */
	check("step after uc_link", step, 3);

	getcontext(&args_ctx);
	args_ctx.uc_stack.ss_sp = args_stack;
	args_ctx.uc_stack.ss_size = sizeof(args_stack);	/* not a multiple */
	args_ctx.uc_link = &main_ctx;
	args_ctx.uc_flags |= _UC_IGNSIGM | _UC_IGNFPU;
	makecontext(&args_ctx, (void (*)(void))many, 9, 1, 2, 3, 4, 5, 6, 7,
	    8, 9);
	swapcontext(&main_ctx, &args_ctx);
	check("step after args", step, 5);

	printf("ctxtest: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
