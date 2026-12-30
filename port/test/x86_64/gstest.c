/*
 * gstest: the GS segment base belongs to the process (sysarch(2)).
 *
 * Set and read back, seen by instructions, not only by the call; kept over
 * preemption by processes with other bases, with the same one and with none;
 * inherited by fork, gone after exec; not allowed into the kernel's half; and
 * restored after a selector load has wiped it.
 *
 *	gstest		all of it
 *	gstest spin N	only hold a base for N seconds (for an NMI, or a look)
 */
#include <sys/types.h>
#include <sys/wait.h>
#include <machine/sysarch.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define CHILDREN	6
#define SECONDS		4

static int failures;
static unsigned long block[CHILDREN + 1][8];

static void
check(const char *what, unsigned long got, unsigned long want)
{
	if (got == want) return;
	printf("gstest: %s: got %#lx, expected %#lx\n", what, got, want);
	failures++;
}

static int
set(unsigned long base)
{
	return sysarch(X86_64_SET_GSBASE, &base);
}

static unsigned long
get(void)
{
	unsigned long base = 0xdead;

	if (sysarch(X86_64_GET_GSBASE, &base) != 0) return 0xbad;
	return base;
}

static unsigned long
gs0(void)
{
	unsigned long v;

	__asm__ volatile("movq %%gs:0, %0" : "=r"(v));
	return v;
}

/* Hold base b, whose first word is want, against everybody else. */
static int
hold(unsigned long *b, unsigned long want, int seconds)
{
	time_t end = time(NULL) + seconds;
	unsigned long n;

	if (set((unsigned long)b) != 0) return 1;
	do {
		for (n = 0; n < 200000; n++)
			if (gs0() != want) return 2;
		(void)getppid();	/* a switch to PM and back */
	} while (time(NULL) < end);
	return get() == (unsigned long)b ? 0 : 3;
}

int
main(int argc, char **argv)
{
	int i, st;

	if (argc > 1 && !strcmp(argv[1], "execed"))
		return get() == 0 ? 0 : 1;
	if (argc > 2 && !strcmp(argv[1], "spin")) {
		block[0][0] = 0x5151;
		i = hold(block[0], 0x5151, atoi(argv[2]));
		printf("gstest spin: %s\n", i ? "FAILED" : "ok");
		return i;
	}

	check("base at start", get(), 0);

	block[0][0] = 0x1234;
	check("set", set((unsigned long)block[0]), 0);
	check("get", get(), (unsigned long)block[0]);
	check("gs:0", gs0(), 0x1234);

	/* The kernel's half, and the hole below it. */
	errno = 0;
	check("set, kernel half", set(0xffff800000000000UL), -1UL);
	check("errno", errno, EINVAL);
	check("set, not canonical", set(0x0000800000000000UL), -1UL);
	check("base after refusals", get(), (unsigned long)block[0]);
	errno = 0;
	check("unknown request", sysarch(12345, NULL), -1UL);
	check("errno", errno, EINVAL);

	/* Loading a selector brings in its base, zero; setting the same base
	 * as before has to work all the same. */
	__asm__ volatile("mov %%ss, %%eax; mov %%eax, %%gs" ::: "eax");
	i = get() == 0;
	__asm__ volatile("mov %0, %%gs" :: "r"(0));
	check("set after a selector", set((unsigned long)block[0]), 0);
	check("gs:0 after a selector", gs0(), 0x1234);
	/* Unless a switch came in between and put the base back. */
	if (!i) printf("gstest: the selector's zero was not seen\n");

	fflush(stdout);
	if (fork() == 0)
		_exit(get() == (unsigned long)block[0] && gs0() == 0x1234 ?
		    0 : 1);
	wait(&st);
	check("fork inherits", st, 0);

	if (fork() == 0) {
		execl(argv[0], argv[0], "execed", (char *)NULL);
		_exit(9);
	}
	wait(&st);
	check("exec forgets", st, 0);

	/* Children 0 and 1 use the same address with different contents;
	 * the last one has no base at all. */
	for (i = 0; i < CHILDREN; i++) {
		if (fork() != 0) continue;
		if (i == CHILDREN - 1) {
			time_t end = time(NULL) + SECONDS;

			set(0);
			while (time(NULL) < end)
				if (get() != 0) _exit(4);
			_exit(0);
		}
		block[i == 0 ? 1 : i][0] = 0x1000 + i;
		_exit(hold(block[i == 0 ? 1 : i], 0x1000 + i, SECONDS));
	}
	for (i = 0; i < CHILDREN; i++) {
		wait(&st);
		check("a child among others", st, 0);
	}
	check("the parent's base", gs0(), 0x1234);

	printf("gstest: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
