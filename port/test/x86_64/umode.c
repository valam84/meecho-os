/*
 * Run a static x86_64 MEECHO program on an x86_64 Linux host.
 *
 *	gcc -O2 -o umode umode.c && ./umode ~/hello-x86_64/hello
 *
 * The processor is the same and the only way out of a MEECHO program is the
 * SYSCALL instruction, so ptrace can stop every one of them before Linux
 * looks at it (PTRACE_SYSEMU) and answer in place of the kernel and the
 * servers. What that checks needs no kernel of our own: crt0, constructors,
 * TLS, the message layout, and everything in libc that only computes.
 *
 * Answered: write to a descriptor, brk, anonymous mmap and munmap, exit,
 * getpid, hw.pagesize, the thread pointer. Everything else gets ENOSYS, as from a server
 * that does not know the call; -v prints each call. A program that has not
 * finished in 50 seconds is stopped, and where it was is printed.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <unistd.h>

/* <minix/ipcconst.h>, <machine/ipcconst.h>, <minix/callnr.h>, <minix/com.h> */
#define SENDREC		3
#define SETFSBASE	34
#define PM_EXIT		1
#define PM_GETPID	4
#define VFS_WRITE	0x101
#define VM_BRK		0xC02
#define VM_MMAP		0xC0A
#define VM_MUNMAP	0xC11
#define MIB_SYSCTL	0x1800
#define M_ENOSYS	78
#define M_EFAULT	14

struct msg {			/* struct message, 128 bytes */
	int32_t source, type;
	union {
		uint8_t raw[120];
		struct { int32_t fd; uint64_t buf, len, cum; } rw;
		struct { int32_t status; } exit;
		struct { uint64_t addr; } brk;
		struct {
			int64_t off; uint64_t addr, len;
			int32_t prot, flags, fd, forwhom;
			uint64_t ret;
		} mmap;
		struct {
			uint64_t oldp, oldlen, newp, newlen;
			uint32_t namelen;
			uint64_t namep;
			int32_t name[8];
		} sysctl;
	} u;
};
_Static_assert(sizeof(struct msg) == 128, "message");

static pid_t pid;
static int verbose;

static void
die(const char *what)
{
	perror(what);
	kill(pid, SIGKILL);
	exit(125);
}

static void
too_long(int sig)
{
	(void)sig;
	kill(pid, SIGSTOP);
}

static int
copy(uint64_t addr, void *buf, size_t len, int out)
{
	struct iovec l = { buf, len }, r = { (void *)addr, len };
	ssize_t n = out ? process_vm_writev(pid, &l, 1, &r, 1, 0)
	    : process_vm_readv(pid, &l, 1, &r, 1, 0);

	return n == (ssize_t)len ? 0 : -1;
}

/* Make the program itself execute one Linux system call. */
static int64_t
linux_call(long nr, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
	struct user_regs_struct save, r;
	int i, st;

	if (ptrace(PTRACE_GETREGS, pid, 0, &save)) die("getregs");
	r = save;
	r.rip -= 2;		/* back onto the syscall instruction */
	r.rax = nr; r.rdi = a; r.rsi = b; r.rdx = c; r.r10 = d;
	r.r8 = -1; r.r9 = 0;
	if (ptrace(PTRACE_SETREGS, pid, 0, &r)) die("setregs");
	/* the exit of the emulated call, then the entry and exit of this one */
	for (i = 0; i < 3; i++) {
		if (ptrace(PTRACE_SYSCALL, pid, 0, 0)) die("ptrace");
		if (waitpid(pid, &st, 0) < 0 || !WIFSTOPPED(st)) die("wait");
	}
	if (ptrace(PTRACE_GETREGS, pid, 0, &r)) die("getregs");
	if (ptrace(PTRACE_SETREGS, pid, 0, &save)) die("setregs");
	return (int64_t)r.rax;
}

static int
serve(struct msg *m)
{
	static uint64_t brk_end;
	int64_t p;

	switch (m->type) {
	case PM_EXIT:
		kill(pid, SIGKILL);
		waitpid(pid, NULL, 0);
		exit(m->u.exit.status & 0xff);
	case PM_GETPID:
		return pid;
	case VFS_WRITE: {
		char *b = malloc(m->u.rw.len + 1);
		ssize_t n;

		if (copy(m->u.rw.buf, b, m->u.rw.len, 0)) {
			free(b);
			return -M_EFAULT;
		}
		n = write(m->u.rw.fd, b, m->u.rw.len);
		free(b);
		return n < 0 ? -5 : (int)n;
	}
	case VM_BRK: {
		uint64_t want = (m->u.brk.addr + 4095) & ~4095UL;

		/* Pages the image has already are left alone. */
		if (brk_end == 0) brk_end = m->u.brk.addr & ~4095UL;
		while (brk_end < want) {
			p = linux_call(SYS_mmap, brk_end, 4096, 3,
			    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE);
			if (p < 0 && p != -EEXIST) return -12;
			brk_end += 4096;
		}
		return 0;
	}
	case VM_MMAP:
		if (m->u.mmap.fd != -1) return -M_ENOSYS;
		/* MAP_FIXED is 0x10 on both sides */
		p = linux_call(SYS_mmap, m->u.mmap.addr, m->u.mmap.len,
		    m->u.mmap.prot & 7, MAP_PRIVATE | MAP_ANONYMOUS |
		    MAP_32BIT | (m->u.mmap.flags & MAP_FIXED));
		if (p < 0) return -12;
		m->u.mmap.ret = p;
		return 0;
	case VM_MUNMAP:
		return linux_call(SYS_munmap, m->u.mmap.addr, m->u.mmap.len,
		    0, 0) ? -22 : 0;
	case MIB_SYSCTL: {
		int32_t pagesize = 4096;

		/* hw.pagesize, which malloc cannot do without */
		if (m->u.sysctl.namelen != 2 || m->u.sysctl.name[0] != 6 ||
		    m->u.sysctl.name[1] != 7 || m->u.sysctl.oldlen < 4)
			return -M_ENOSYS;
		if (copy(m->u.sysctl.oldp, &pagesize, 4, 1)) return -M_EFAULT;
		memset(&m->u, 0, sizeof(m->u));
		*(uint64_t *)m->u.raw = 4;	/* oldlen */
		return 0;
	}
	}
	return -M_ENOSYS;
}

int
main(int argc, char **argv)
{
	struct user_regs_struct r;
	struct msg m;
	int st, sig = 0, first = 1;

	if (argc > 1 && !strcmp(argv[1], "-v")) {
		verbose = 1;
		argc--, argv++;
	}
	if (argc < 2) {
		fprintf(stderr, "usage: umode [-v] program [args]\n");
		return 125;
	}
	if ((pid = fork()) == 0) {
		ptrace(PTRACE_TRACEME, 0, 0, 0);
		execv(argv[1], argv + 1);
		perror(argv[1]);
		_exit(125);
	}
	signal(SIGALRM, too_long);
	alarm(50);
	for (;;) {
		if (waitpid(pid, &st, 0) < 0) die("waitpid");
		if (WIFEXITED(st)) return WEXITSTATUS(st);
		if (WIFSIGNALED(st)) {
			fprintf(stderr, "umode: killed by signal %d\n",
			    WTERMSIG(st));
			return 128 + WTERMSIG(st);
		}
		if (ptrace(PTRACE_GETREGS, pid, 0, &r)) die("getregs");
		if (first) {
			/*
			 * exec has just happened. Linux left argc, argv and
			 * envp on the stack; MEECHO passes struct ps_strings
			 * in rbx instead (lib/csu/arch/x86_64/crt0.S).
			 */
			struct {
				uint64_t argv; int32_t argc, pad;
				uint64_t envp; int32_t envc, pad2;
			} ps = { 0 };
			uint64_t n, v;

			ptrace(PTRACE_SETOPTIONS, pid, 0, PTRACE_O_EXITKILL);
			if (copy(r.rsp, &n, 8, 0)) die("stack");
			ps.argc = n;
			ps.argv = r.rsp + 8;
			ps.envp = ps.argv + 8 * (n + 1);
			while (!copy(ps.envp + 8 * ps.envc, &v, 8, 0) && v)
				ps.envc++;
			r.rsp = (r.rsp - 256) & ~15UL;
			r.rbx = r.rsp + 64;
			r.rcx = r.rdx = 0;
			if (copy(r.rbx, &ps, sizeof(ps), 1)) die("ps_strings");
			if (ptrace(PTRACE_SETREGS, pid, 0, &r)) die("setregs");
			first = 0;
		} else if (WSTOPSIG(st) != SIGTRAP) {
			sig = WSTOPSIG(st);
			fprintf(stderr, "umode: signal %d at %#llx, rsp %#llx\n",
			    sig, r.rip, r.rsp);
			if (sig == SIGSTOP) {
				kill(pid, SIGKILL);
				return 124;
			}
		} else {
			uint64_t nr = r.orig_rax;

			if (nr == SETFSBASE) {
				r.fs_base = r.rdi;
				r.rax = 0;
			} else if (nr == SENDREC) {
				r.rax = 0;
				if (copy(r.rsi, &m, sizeof(m), 0)) {
					r.rax = -M_EFAULT;
				} else {
					int type = m.type;

					m.type = serve(&m);
					m.source = r.rdi;
					if (verbose)
						fprintf(stderr, "umode: call "
						    "%#x to %d: %d\n", type,
						    (int)r.rdi, m.type);
					copy(r.rsi, &m, sizeof(m), 1);
				}
			} else {
				if (verbose)
					fprintf(stderr, "umode: trap %ld\n",
					    (long)nr);
				r.rax = -M_ENOSYS;
			}
			/* What SYSCALL destroys on the real thing. */
			r.rcx = 0xdeadbeefcafeUL;
			r.r11 = 0xdeadbeefcafeUL;
			if (ptrace(PTRACE_SETREGS, pid, 0, &r)) die("setregs");
		}
		if (ptrace(PTRACE_SYSEMU, pid, 0, sig)) die("ptrace");
		sig = 0;
	}
}
