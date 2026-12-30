/* Start-up: the thread and process blocks, the stack, the entry point. */
#include "winrun.h"
#include <sys/mman.h>
#include <machine/sysarch.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int trace;
u8 teb[0x2000] __aligned(4096), peb[0x1000] __aligned(4096);
static const char *program_name;

static void __dead __printflike(3, 0)
last_words(int status, const char *who, const char *fmt, va_list ap)
{
	flush_all();
	restore_console();
	fprintf(stderr, "%s: ", who);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	_exit(status);
}

/* The program cannot be run: the shell's 126. */
void
die(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	last_words(126, "winrun", fmt, ap);
}

/* It ran into something MEECHO does not have yet: 127. */
void
unsupported(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	last_words(127, program_name, fmt, ap);
}

void
trace_call(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	fputs("winrun: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

/*
 * ExitProcess.  A status here has eight bits and Windows' has 32: a failure
 * whose low eight bits are zero must not come out as success.
 */
void
leave(u32 status)
{
	static int leaving;

	if (!leaving++)
		notify_modules(0);
	flush_all();
	flush_views();
	restore_console();
	delete_on_exit();
	_exit(status != 0 && (status & 0xff) == 0 ? 255 : (int)(status & 0xff));
}

static void
put_string(u8 *where, const char *s)
{
	wc *w = dup16(s);

	FIELD(u16, where, 0) = len16(w) * 2;
	FIELD(u16, where, 2) = len16(w) * 2 + 2;
	FIELD(wc *, where, 8) = w;
}

static void
set_blocks(u8 *stack, u64 size)
{
	static u8 params[0x500], ldr[0x60];
	void *self = teb;
	int i;

	FIELD(u8 *, teb, 0x08) = stack + size;
	FIELD(u8 *, teb, 0x10) = stack;
	FIELD(u8 *, teb, 0x30) = teb;
	FIELD(u64, teb, 0x40) = getpid();
	FIELD(u64, teb, 0x48) = getpid();
	FIELD(u8 **, teb, 0x58) = tls_slots;
	FIELD(u8 *, teb, 0x60) = peb;
	FIELD(u8 *, teb, 0x1478) = stack;

	FIELD(u8 *, peb, 0x18) = ldr;
	FIELD(u8 *, peb, 0x20) = params;
	FIELD(u64, peb, 0x30) = (u64)&the_heap;
	FIELD(u32, peb, 0xb8) = 1;		/* processors */
	FIELD(u32, peb, 0x118) = 10;		/* Windows 10 */
	FIELD(u16, peb, 0x120) = 19045;
	FIELD(u32, peb, 0x124) = 2;
	FIELD(u32, ldr, 0) = 0x58;
	FIELD(u8, ldr, 4) = 1;
	for (i = 0x10; i <= 0x30; i += 0x10)	/* three empty lists */
		FIELD(u8 *, ldr, i) = FIELD(u8 *, ldr, i + 8) = ldr + i;
	FIELD(u32, params, 0) = FIELD(u32, params, 4) = sizeof(params);
	FIELD(u32, params, 8) = 1;		/* normalised */
	for (i = 0; i < 3; i++)
		FIELD(HANDLE, params, 0x20 + 8 * i) = handle_of_fd(i);

	if (sysarch(X86_64_SET_GSBASE, &self) != 0)
		die("this kernel keeps no GS base for a process");
}

int
main(int argc, char **argv, char **envp)
{
	u64 stack_size;
	u8 *stack, *params, *o;

	while (argc > 1 && strcmp(argv[1], "-t") == 0)
		argc--, argv++, trace = 1;
	if (getenv("WINRUN_TRACE") != NULL)
		trace = 1;
	if (argc < 2) {
		fprintf(stderr, "usage: winrun [-t] program.exe [argument ...]\n");
		return 126;
	}
	program_name = argv[1];
	signal(SIGPIPE, SIG_IGN);	/* a write says so instead */
	set_environment(envp);
	set_command_line(argc - 1, argv + 1);

	load_program(argv[1]);
	o = the_program->base + FIELD(u32, the_program->base, 0x3c) + 24;
	if (FIELD(u16, the_program->base,
	    FIELD(u32, the_program->base, 0x3c) + 22) & 0x2000)
		die("a DLL, not a program");
	if (FIELD(u16, o, 68) == 1)
		die("a driver, not a program");

	/* The stack the file asks for, and one page more that is ours. */
	stack_size = ROUND(FIELD(u64, o, 72), 65536);
	if (stack_size < 1 << 20)
		stack_size = 1 << 20;
	if (stack_size > 256 << 20)
		stack_size = 256 << 20;
	stack = mmap(NULL, stack_size, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANON, -1, 0);
	if (stack == MAP_FAILED)
		die("no memory for a stack of %llu KB",
		    (unsigned long long)stack_size / 1024);
	set_blocks(stack, stack_size);
	params = FIELD(u8 *, peb, 0x20);
	FIELD(u8 *, peb, 0x10) = the_program->base;
	put_string(params + 0x60, the_program->path);
	put_string(params + 0x70, command_line);

	TRACE("starts");
	notify_modules(1);
	if (the_program->entry == 0)
		die("no entry point");
	leave(call_on_stack(the_program->base + the_program->entry, peb,
	    stack + stack_size - 256));
}
