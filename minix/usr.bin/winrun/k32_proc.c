/*
 * kernel32: the process, its command line and environment, other processes,
 * modules.  CreateProcess() starts what it is given with execve(), so a
 * Windows program can run MEECHO's own programs as well as Windows ones.
 */
#include "winrun.h"
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

/* How a parent's exact command line reaches a Windows child. */
#define RAW_COMMAND	"WINRUN_COMMAND_LINE"
#define INHERITED	"WINRUN_HANDLES"

char *command_line;
wc *command_line16;
char **win_env;
static int n_env;

/* ---- the environment ---- */

static int
env_index(const char *name, size_t n)
{
	int i;

	for (i = 0; i < n_env; i++)
		if (strncasecmp(win_env[i], name, n) == 0 &&
		    win_env[i][n] == '=')
			return i;
	return -1;
}

char *
get_env(const char *name)
{
	int i = env_index(name, strlen(name));

	return i < 0 ? NULL : win_env[i] + strlen(name) + 1;
}

/* A NULL value takes the variable away. */
int
set_env(const char *name, const char *value)
{
	int i = env_index(name, strlen(name));
	char *s = NULL;

	if (value != NULL && asprintf(&s, "%s=%s", name, value) < 0)
		die("out of memory");
	if (s == NULL) {
		if (i < 0)
			return 0;
		/* The old string may still be in the program's hands. */
		win_env[i] = win_env[--n_env];
		win_env[n_env] = NULL;
	} else if (i >= 0)
		win_env[i] = s;
	else {
		if ((win_env = realloc(win_env,
		    (n_env + 2) * sizeof(*win_env))) == NULL)
			die("out of memory");
		win_env[n_env++] = s;
		win_env[n_env] = NULL;
	}
	return 1;
}

void
set_environment(char **envp)
{
	static const char *const usual[][2] = {
		{ "TMP", "C:\\tmp" }, { "TEMP", "C:\\tmp" },
		{ "SystemDrive", "C:" }, { "SystemRoot", "C:\\Windows" },
		{ "windir", "C:\\Windows" }, { "OS", "Windows_NT" },
		{ "PATHEXT", ".EXE" }, { "PROCESSOR_ARCHITECTURE", "AMD64" },
		{ "NUMBER_OF_PROCESSORS", "1" },
	};
	char *p;
	size_t i;

	win_env = calloc(1, sizeof(*win_env));
	for (; *envp != NULL; envp++) {
		char *name = strdup(*envp);

		if ((p = strchr(name, '=')) != NULL && p != name) {
			*p++ = '\0';
			if (strcmp(name, "PATH") == 0)
				p = win_pathlist(p);
			if (strcmp(name, RAW_COMMAND) == 0)
				command_line = strdup(p);
			else if (strcmp(name, INHERITED) == 0)
				take_handles(p);
			else
				set_env(name, p);
		}
		free(name);
	}
	for (i = 0; i < NELEM(usual); i++)
		if (get_env(usual[i][0]) == NULL)
			set_env(usual[i][0], usual[i][1]);
	if (get_env("USERPROFILE") == NULL && (p = get_env("HOME")) != NULL)
		set_env("USERPROFILE", p = full_path(p));
}

/* ---- the command line ---- */

/* Quote an argument so that the usual parser finds it again. */
static void
append_argument(char **line, const char *a)
{
	char *q, *d, *more;
	size_t slashes = 0, i;

	if ((q = malloc(2 * strlen(a) + 4)) == NULL)
		die("out of memory");
	d = q;
	if (*a != '\0' && a[strcspn(a, " \t\n\v\"")] == '\0')
		strcpy(q, a);
	else {
		*d++ = '"';
		for (; *a; a++) {
			if (*a == '"')
				for (i = 0; i <= slashes; i++)
					*d++ = '\\';
			slashes = *a == '\\' ? slashes + 1 : 0;
			*d++ = *a;
		}
		for (i = 0; i < slashes; i++)
			*d++ = '\\';
		*d++ = '"';
		*d = '\0';
	}
	if (asprintf(&more, "%s%s%s", *line, **line ? " " : "", q) < 0)
		die("out of memory");
	free(q);
	free(*line);
	*line = more;
}

void
set_command_line(int argc, char **argv)
{
	if (command_line == NULL) {
		command_line = strdup("");
		while (argc-- > 0)
			append_argument(&command_line, *argv++);
	}
	command_line16 = dup16(command_line);
}

/*
 * The C run-time's rules: 2n backslashes before a quote make n, 2n+1 make n
 * and the quote itself; two quotes inside a quoted part make one.  In the
 * program's own name, the first word, a backslash is always itself.
 */
char **
split_command_line(const char *s, int *count)
{
	char **v = calloc(strlen(s) / 2 + 3, sizeof(*v));
	char *d = malloc(strlen(s) + 2);
	int n = 0, quoted;

	if (v == NULL || d == NULL)
		die("out of memory");
	while (*s == ' ' || *s == '\t')
		s++;
	while (*s) {
		v[n] = d;
		for (quoted = 0; *s && (quoted || (*s != ' ' && *s != '\t')); ) {
			size_t k = n > 0 ? strspn(s, "\\") : 0, i;

			if (n > 0 && k > 0) {
				if (s[k] != '"') {
					memcpy(d, s, k);
					d += k;
					s += k;
					continue;
				}
				for (i = 0; i < k / 2; i++)
					*d++ = '\\';
				s += k;
				if (k & 1) {
					*d++ = *s++;
					continue;
				}
			}
			if (*s == '"') {
				s++;
				if (n > 0 && quoted && *s == '"')
					*d++ = *s++;
				else
					quoted = !quoted;
				continue;
			}
			*d++ = *s++;
		}
		*d++ = '\0';
		n++;
		while (*s == ' ' || *s == '\t')
			s++;
	}
	if (count != NULL)
		*count = n;
	return v;
}

static W char *GetCommandLineA(void) { return command_line; }
static W wc *GetCommandLineW(void) { return command_line16; }

/* ---- environment calls ---- */

static u32
no_variable(void)
{
	last_error = ERROR_ENVVAR_NOT_FOUND;
	return 0;
}

static W u32
GetEnvironmentVariableA(const char *name, char *buf, u32 room)
{
	const char *v = get_env(name);

	if (v == NULL)
		return no_variable();
	last_error = 0;
	if (strlen(v) + 1 > room)
		return strlen(v) + 1;
	strcpy(buf, v);
	return strlen(v);
}

static W u32
GetEnvironmentVariableW(const wc *name, wc *buf, u32 room)
{
	char *n = dup8(name);
	const char *v = get_env(n);
	size_t len;

	free(n);
	if (v == NULL)
		return no_variable();
	last_error = 0;
	len = to16(v, strlen(v) + 1, NULL, 0);
	if (len > room)
		return len;
	to16(v, strlen(v) + 1, buf, room);
	return len - 1;
}

static W BOOL
SetEnvironmentVariableA(const char *name, const char *value)
{
	if (*name == '\0' || strchr(name, '=') != NULL)
		return fail(ERROR_INVALID_PARAMETER);
	return set_env(name, value) || no_variable();
}

static W BOOL
SetEnvironmentVariableW(const wc *name, const wc *value)
{
	char *n = dup8(name), *v = dup8(value);
	BOOL r = SetEnvironmentVariableA(n, v);

	free(n);
	free(v);
	return r;
}

static W wc *
GetEnvironmentStringsW(void)
{
	size_t n = 1, len;
	wc *block, *d;
	int i;

	for (i = 0; i < n_env; i++)
		n += to16(win_env[i], strlen(win_env[i]) + 1, NULL, 0);
	if ((block = d = calloc(n + 1, 2)) == NULL)
		die("out of memory");
	for (i = 0; i < n_env; i++) {
		len = strlen(win_env[i]) + 1;
		d += to16(win_env[i], len, d, n - (d - block));
	}
	return block;
}

static W char *
GetEnvironmentStringsA(void)
{
	size_t n = 2;
	char *block, *d;
	int i;

	for (i = 0; i < n_env; i++)
		n += strlen(win_env[i]) + 1;
	if ((block = d = calloc(n, 1)) == NULL)
		die("out of memory");
	for (i = 0; i < n_env; i++)
		d = stpcpy(d, win_env[i]) + 1;
	return block;
}

static W BOOL FreeEnvironmentStringsW(void *p) { free(p); return 1; }

static W u32
ExpandEnvironmentStringsA(const char *s, char *buf, u32 room)
{
	u32 n = 0;

#define PUT(c)	do { if (n < room) buf[n] = (c); n++; } while (0)
	while (*s) {
		const char *e = *s == '%' ? strchr(s + 1, '%') : NULL, *v;
		int i;

		if (e != NULL && (i = env_index(s + 1, e - s - 1)) >= 0) {
			for (v = win_env[i] + (e - s); *v; v++)
				PUT(*v);
			s = e + 1;
		} else {
			PUT(*s);
			s++;
		}
	}
	PUT('\0');
	return n;
}

static W u32
ExpandEnvironmentStringsW(const wc *s, wc *buf, u32 room)
{
	char *n = dup8(s), *big;
	u32 len = ExpandEnvironmentStringsA(n, NULL, 0);
	size_t r;

	if ((big = malloc(len)) == NULL)
		die("out of memory");
	ExpandEnvironmentStringsA(n, big, len);
	r = to16(big, len, buf, room);
	free(n);
	free(big);
	return r;
}

/* ---- other processes ---- */

static int
is_windows_program(const char *path)
{
	char head[2] = "";
	int fd = open(path, O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return 0;
	(void)read(fd, head, 2);
	close(fd);
	return head[0] == 'M' && head[1] == 'Z';
}

/* Start path; -1 with errno set if it could not be. */
pid_t
spawn(const char *path, const char *line, char *const *argv,
    const int fds[3], const char *dir, int inherit)
{
	int report[2], e = 0, i, n = 0;
	char **env, *p, *handles;
	pid_t pid;

	/* This system's PATH again for the child. */
	if ((env = calloc(n_env + 3, sizeof(*env))) == NULL)
		die("out of memory");
	for (i = 0; i < n_env; i++)
		if (strncasecmp(win_env[i], "PATH=", 5) == 0) {
			p = unix_pathlist(win_env[i] + 5);
			if (asprintf(&env[n++], "PATH=%s", p) < 0)
				die("out of memory");
			free(p);
		} else
			env[n++] = win_env[i];
	if (line != NULL && is_windows_program(path)) {
		if (asprintf(&env[n++], RAW_COMMAND "=%s", line) < 0)
			die("out of memory");
		if (inherit) {
			handles = list_handles();
			if (asprintf(&env[n++], INHERITED "=%s", handles) < 0)
				die("out of memory");
			free(handles);
		}
	}
	if (pipe2(report, O_CLOEXEC) != 0)
		return -1;
	restore_console();
	flush_all();
	lock();			/* the child will look at the handles */
	pid = fork();
	if (pid != 0)
		unlock(NULL);
	if (pid == 0) {
		int moved[3];

		signal(SIGPIPE, SIG_DFL);
		for (i = 0; i < 3; i++)
			moved[i] = fds != NULL && fds[i] >= 0 ?
			    fcntl(fds[i], F_DUPFD_CLOEXEC, 3) : -1;
		for (i = 0; i < 3; i++)
			if (moved[i] >= 0)
				dup2(moved[i], i);
			else if (fds != NULL)
				close(i);
		if (inherit)
			keep_handles();
		if (dir == NULL || chdir(dir) == 0)
			execve(path, argv, env);
		e = errno;
		(void)write(report[1], &e, sizeof(e));
		_exit(127);
	}
	i = errno;
	close(report[1]);
	if (pid > 0 && read(report[0], &e, sizeof(e)) == sizeof(e)) {
		waitpid(pid, NULL, 0);
		pid = -1;
		i = e;
	}
	close(report[0]);
	free(env);
	errno = i;
	return pid;
}

/* The command's first word names the program; it may hold spaces unquoted. */
static char *
program_of(const char *line)
{
	char *copy, *p, *u = NULL, save;

	while (*line == ' ' || *line == '\t')
		line++;
	copy = strdup(line);
	if (*copy == '"') {
		copy[1 + strcspn(copy + 1, "\"")] = '\0';
		u = search_program(copy + 1, NULL);
	} else
		for (p = copy; u == NULL && *p; ) {
			p += strcspn(p, " \t");
			save = *p;
			*p = '\0';
			u = search_program(copy, NULL);
			*p = save;
			p += strspn(p, " \t");
		}
	free(copy);
	return u;
}

static void
apply_env_block(const void *block, int wide, char ***saved, int *n_saved)
{
	const char *a = block;
	const wc *w = block;

	*saved = win_env;
	*n_saved = n_env;
	win_env = calloc(1, sizeof(*win_env));
	n_env = 0;
	while (wide ? *w != 0 : *a != '\0') {
		char *s = wide ? dup8(w) : strdup(a), *eq = strchr(s + 1, '=');

		if (*s && eq != NULL && *s != '=') {
			*eq = '\0';
			set_env(s, eq + 1);
		}
		if (wide)
			w += len16(w) + 1;
		else
			a += strlen(a) + 1;
		free(s);
	}
}

/* Let the next spawn() give env to the child; NULL: our own again. */
void
use_environment(char **env)
{
	static char **own;
	static int n_own;

	if (env != NULL) {
		own = win_env;
		n_own = n_env;
		win_env = env;
		for (n_env = 0; env[n_env] != NULL; n_env++)
			;
	} else if (own != NULL) {
		win_env = own;
		n_env = n_own;
		own = NULL;
	}
}

static BOOL
create_process(const char *app, const char *line, BOOL inherit, u32 flags,
    const void *env, const char *dir, u8 *si, u8 *pi)
{
	int fds[3], use = FIELD(u32, si, 60) & 0x100, i, n_saved = 0;
	char *path, **argv, **saved = NULL, *udir = NULL, *made = NULL;
	struct object *o;
	pid_t pid;

	path = app != NULL ? search_program(app, "") :
	    line != NULL ? program_of(line) : NULL;
	TRACE("CreateProcess(%s, %s) = %s", app != NULL ? app : "-",
	    line != NULL ? line : "-", path != NULL ? path : "-");
	if (path == NULL)
		return fail(ERROR_FILE_NOT_FOUND);
	if (line == NULL) {
		made = strdup("");
		append_argument(&made, app);
		line = made;
	}
	argv = split_command_line(line, NULL);
	if (argv[0] == NULL)
		argv[0] = path;
	if (use)
		for (i = 0; i < 3; i++) {
			HANDLE h = FIELD(HANDLE, si, 80 + 8 * i);

			fds[i] = h != NULL && h != INVALID ? fd_of(h) : -1;
		}
	if (dir != NULL)
		udir = unix_path(dir);
	if (env != NULL)
		apply_env_block(env, flags & 0x400, &saved, &n_saved);
	pid = spawn(path, line, argv, use ? fds : NULL, udir, inherit);
	if (env != NULL) {
		i = errno;
		win_env = saved;
		n_env = n_saved;
		errno = i;
	}
	if (pid < 0)
		fail_errno();
	free(argv[0] == path ? NULL : argv[0]);
	free(argv), free(path), free(udir), free(made);
	if (pid < 0)
		return 0;
	o = new_object(H_PROCESS);
	o->pid = pid;
	FIELD(HANDLE, pi, 0) = new_handle(o);
	FIELD(HANDLE, pi, 8) = new_handle(o);	/* its one thread */
	FIELD(u32, pi, 16) = FIELD(u32, pi, 20) = pid;
	return 1;
}

static W BOOL
CreateProcessA(const char *app, char *line, void *psa, void *tsa,
    BOOL inherit, u32 flags, void *env, const char *dir, u8 *si, u8 *pi)
{
	return create_process(app, line, inherit, flags, env, dir, si, pi);
}

W BOOL
CreateProcessW(const wc *app, wc *line, void *psa, void *tsa,
    BOOL inherit, u32 flags, void *env, const wc *dir, u8 *si, u8 *pi)
{
	char *a = dup8(app), *l = dup8(line), *d = dup8(dir);
	BOOL r = create_process(a, l, inherit, flags, env, d, si, pi);

	free(a), free(l), free(d);
	return r;
}

static BOOL
do_reap(struct object *o, int block)
{
	int status;
	pid_t r;

	while (!o->done) {
		r = waitpid(o->pid, &status, block ? 0 : WNOHANG);
		if (r == 0)
			return 0;
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0) {
			/* Not a child of ours: look whether it is there. */
			if (kill(o->pid, 0) != 0 && errno == ESRCH) {
				o->done = 1;
				break;
			}
			if (!block)
				return 0;
			usleep(20000);
			continue;
		}
		o->done = 1;
		o->status = WIFEXITED(status) ? (u32)WEXITSTATUS(status) :
		    WTERMSIG(status) == SIGINT ? 0xc000013a :
		    WTERMSIG(status) == SIGSEGV ? 0xc0000005 :
		    128u + WTERMSIG(status);
	}
	return 1;
}

/*
 * Has the process ended?  With block set, wait until it has: only when there
 * is no other thread.
 */
BOOL
reap(struct object *o, int block)
{
	static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER;
	BOOL r;

	if (block && running > 1) {
		while (!reap(o, 0))
			usleep(5000);
		return 1;
	}
	pthread_mutex_lock(&one);
	r = do_reap(o, block);
	pthread_mutex_unlock(&one);
	return r;
}

static W BOOL
GetExitCodeProcess(HANDLE h, u32 *code)
{
	struct object *o;

	if (h == INVALID) {
		*code = 259;			/* STILL_ACTIVE */
		return 1;
	}
	if ((o = object_of(h, H_PROCESS)) == NULL)
		return 0;
	*code = reap(o, 0) ? o->status : 259;
	return 1;
}

static W BOOL
TerminateProcess(HANDLE h, u32 code)
{
	struct object *o;

	if (h == INVALID) {
		restore_console();
		_exit(code != 0 && (code & 0xff) == 0 ? 255 : (int)code & 0xff);
	}
	if ((o = object_of(h, H_PROCESS)) == NULL)
		return 0;
	if (reap(o, 0))
		return fail(ERROR_ACCESS_DENIED);
	if (kill(o->pid, SIGKILL) != 0)
		return fail_errno();
	reap(o, 1);
	o->status = code;
	return 1;
}

static W HANDLE
OpenProcess(u32 access, BOOL inherit, u32 pid)
{
	struct object *o;

	if (pid == (u32)getpid())
		return INVALID;
	if (pid == 0 || (kill(pid, 0) != 0 && errno == ESRCH))
		return fail(ERROR_INVALID_PARAMETER), NULL;
	o = new_object(H_PROCESS);
	o->pid = pid;
	return new_handle(o);
}

static W void ExitProcess(u32 code) { leave(code); }
static W HANDLE GetCurrentProcess(void) { return INVALID; }
static W u32 GetCurrentProcessId(void) { return getpid(); }

static W u32
GetProcessId(HANDLE h)
{
	struct object *o;

	if (h == INVALID)
		return getpid();
	return (o = object_of(h, H_PROCESS)) != NULL ? o->pid : 0;
}

int
processors(void)
{
	static int n;

	if (n == 0 && ((n = sysconf(_SC_NPROCESSORS_ONLN)) < 1 || n > 63))
		n = 1;
	return n;
}

static u64
time_of(const struct timeval *t)
{
	return (u64)t->tv_sec * 10000000 + t->tv_usec * 10;
}

static W BOOL
GetProcessTimes(HANDLE h, u64 *made, u64 *ended, u64 *kernel, u64 *user)
{
	struct rusage ru;

	getrusage(h == INVALID ? RUSAGE_SELF : RUSAGE_CHILDREN, &ru);
	*made = *ended = 0;
	*kernel = time_of(&ru.ru_stime);
	*user = time_of(&ru.ru_utime);
	return 1;
}

static W BOOL
GetProcessAffinityMask(HANDLE h, u64 *mine, u64 *all)
{
	*mine = *all = (1ULL << processors()) - 1;
	return 1;
}
static W BOOL SetProcessAffinityMask(HANDLE h, u64 mask) { return 1; }
static W BOOL SetPriorityClass(HANDLE h, u32 c) { return 1; }
static W u32 GetPriorityClass(HANDLE h) { return 0x20; }

static void
startup_info(u8 *si)
{
	int i;

	memset(si, 0, 104);
	FIELD(u32, si, 0) = 104;
	FIELD(u32, si, 60) = 0x100;
	for (i = 0; i < 3; i++)
		FIELD(HANDLE, si, 80 + 8 * i) = handle_of_fd(i);
}
static W void GetStartupInfoA(u8 *si) { startup_info(si); }
static W void GetStartupInfoW(u8 *si) { startup_info(si); }

/* ---- modules ---- */

static W HANDLE
GetModuleHandleA(const char *name)
{
	struct module *m = name == NULL ? the_program : find_module(name);

	if (m == NULL)
		return fail(ERROR_MOD_NOT_FOUND), NULL;
	return m->base;
}

static W HANDLE
GetModuleHandleW(const wc *name)
{
	char *n = dup8(name);
	HANDLE h = GetModuleHandleA(n);

	free(n);
	return h;
}

static W BOOL
GetModuleHandleExW(u32 flags, const wc *name, HANDLE *out)
{
	struct module *m;

	if (flags & 4) {
		m = module_at(name);
		*out = m != NULL ? m->base : NULL;
		return m != NULL || fail(ERROR_MOD_NOT_FOUND);
	}
	*out = GetModuleHandleW(name);
	return *out != NULL;
}

static W BOOL
GetModuleHandleExA(u32 flags, const char *name, HANDLE *out)
{
	if (flags & 4)
		return GetModuleHandleExW(flags, (const wc *)name, out);
	*out = GetModuleHandleA(name);
	return *out != NULL;
}

static W HANDLE
LoadLibraryA(const char *name)
{
	struct module *m = load_library(name);

	TRACE("LoadLibrary(%s) = %s", name, m != NULL ? m->path : "none");
	if (m == NULL)
		return fail(ERROR_MOD_NOT_FOUND), NULL;
	notify_modules(1);
	return m->base;
}

static W HANDLE
LoadLibraryW(const wc *name)
{
	char *n = dup8(name);
	HANDLE h = LoadLibraryA(n);

	free(n);
	return h;
}

static W HANDLE LoadLibraryExA(const char *n, HANDLE f, u32 flags)
{ return LoadLibraryA(n); }
static W HANDLE LoadLibraryExW(const wc *n, HANDLE f, u32 flags)
{ return LoadLibraryW(n); }
/* Modules stay mapped for process lifetime. Count explicit releases,
 * without unmapping code used by TLS or by a running callback. */
static W BOOL
FreeLibrary(HANDLE h)
{
	struct module *m;
	LOCKED;

	if (!(m = module_at(h)) || m->base != h)
		return fail(ERROR_INVALID_HANDLE);
	if (m->refs > 0)
		m->refs--;
	return 1;
}

static W void
FreeLibraryAndExitThread(HANDLE h, u32 code)
{
	FreeLibrary(h);
	ExitThread(code);
}

static W void *
GetProcAddress(HANDLE h, const char *name)
{
	struct module *m = h == NULL ? the_program : module_at(h);
	void *f;

	if (m == NULL)
		return fail(ERROR_INVALID_HANDLE), NULL;
	f = (u64)name < 0x10000 ? find_export(m, NULL, (u64)name) :
	    find_export(m, name, 0);
	if ((u64)name >= 0x10000)
		TRACE("GetProcAddress(%s, %s) = %p", m->name, name, f);
	if (f == NULL)
		fail(ERROR_PROC_NOT_FOUND);
	return f;
}

/* Truncated if it has to be, and then the length is the room. */
static W u32
GetModuleFileNameA(HANDLE h, char *buf, u32 room)
{
	struct module *m = h == NULL ? the_program : module_at(h);

	if (m == NULL)
		return fail(ERROR_MOD_NOT_FOUND);
	if (strlcpy(buf, m->path, room) >= room) {
		fail(ERROR_INSUFFICIENT_BUFFER);
		return room;
	}
	last_error = 0;
	return strlen(m->path);
}

static W u32
GetModuleFileNameW(HANDLE h, wc *buf, u32 room)
{
	struct module *m = h == NULL ? the_program : module_at(h);
	size_t n;

	if (m == NULL)
		return fail(ERROR_MOD_NOT_FOUND);
	n = to16(m->path, strlen(m->path) + 1, buf, room);
	if (n > room) {
		if (room > 0)
			buf[room - 1] = 0;
		fail(ERROR_INSUFFICIENT_BUFFER);
		return room;
	}
	last_error = 0;
	return n - 1;
}

/* ---- the machine ---- */

static W void
GetSystemInfo(u8 *si)
{
	memset(si, 0, 48);
	FIELD(u16, si, 0) = 9;			/* x64 */
	FIELD(u32, si, 4) = PAGE;
	FIELD(u64, si, 8) = 0x10000;
	FIELD(u64, si, 16) = 0xefffffff;
	FIELD(u64, si, 24) = (1ULL << processors()) - 1;
	FIELD(u32, si, 32) = processors();
	FIELD(u32, si, 36) = 8664;
	FIELD(u32, si, 40) = 0x10000;
	FIELD(u16, si, 44) = 6;
}

static W u32 GetVersion(void) { return 10 | 19045u << 16; }

static BOOL
version(u8 *v, int wide)
{
	FIELD(u32, v, 4) = 10;
	FIELD(u32, v, 8) = 0;
	FIELD(u32, v, 12) = 19045;
	FIELD(u32, v, 16) = 2;
	FIELD(u16, v, 20) = 0;
	if (FIELD(u32, v, 0) == (wide ? 284 : 156)) {
		memset(v + (wide ? 276 : 148), 0, 8);
		FIELD(u8, v, wide ? 282 : 154) = 1;	/* a workstation */
	}
	return 1;
}
static W BOOL GetVersionExA(u8 *v) { return version(v, 0); }
static W BOOL GetVersionExW(u8 *v) { return version(v, 1); }
static W u32
RtlGetVersion(u8 *v)
{
	if (!v || (*(u32 *)v != 276 && *(u32 *)v != 284))
		return 0xc000000d;
	return version(v, 1) ? 0 : 0xc000000d;
}

static W u64
VerSetConditionMask(u64 mask, u32 type, u8 cmp)
{
	int i;

	for (i = 7; i >= 0; i--)
		if (type & (1u << i))
			return mask | ((u64)(cmp & 7) << (3 * i));
	return mask;
}

/* Major, minor and service pack are compared as a tuple. Build, platform,
 * suite and product type are independent tests. */
static W BOOL
VerifyVersionInfoW(const u8 *v, u32 types, u64 mask)
{
	static const u8 order[] = { 1, 0, 5, 4, 2, 3, 6, 7 };
	static const u32 actual[] = { 0, 10, 19045, 2, 0, 0, 0, 1 };
	static const u16 off[] = { 8, 4, 12, 16, 278, 276, 280, 282 };
	int i, k, op, decided = 0, equal = 1, ok;
	u32 a, b;

	if (!v || !mask || !types || (types & ~255u))
		return fail(ERROR_INVALID_PARAMETER);
	for (i = 0; i < 8; i++) {
		k = order[i];
		if (!(types & (1 << k)) || (i < 4 && decided))
			continue;
		op = mask >> (3 * k) & 7;
		a = actual[k];
		b = k < 4 ? FIELD(u32, v, off[k]) : k == 7 ?
		    v[off[k]] : FIELD(u16, v, off[k]);
		if (k == 6 && (op == 6 || op == 7))
			ok = op == 6 ? (a & b) == b : !b || (a & b);
		else if (!op || op > 5)
			return fail(ERROR_INVALID_PARAMETER);
		else if (i < 4 && a == b) {
			equal = op != 2 && op != 4;
			continue;
		} else {
			ok = op == 1 ? a == b : op == 2 ? a > b :
			    op == 3 ? a >= b : op == 4 ? a < b : a <= b;
			if (i < 4)
				decided = 1;
		}
		if (!ok)
			return fail(1150);
	}
	return decided || equal || fail(1150);
}

/* One processor group. Without host topology information describe one
 * package with one core per online CPU. */
static W BOOL
GetLogicalProcessorInformationEx(u32 rel, u8 *buf, u32 *room)
{
	u32 n = processors(), all = rel == 0xffffffff, i, need = 0;
	u64 mask = (1ULL << n) - 1;

	if (!room || (!all && rel > 4))
		return fail(ERROR_INVALID_PARAMETER);
	if (all || rel == 0)
		need += 48 * n;
	if (all || rel == 1 || rel == 3)
		need += all ? 96 : 48;
	if (all || rel == 4)
		need += 80;
	if (!need)
		return fail(ERROR_NOT_SUPPORTED);
	if (!buf || *room < need) {
		*room = need;
		return fail(ERROR_INSUFFICIENT_BUFFER);
	}
	*room = need;
	memset(buf, 0, need);
	for (i = 0; i < n + 2; i++) {
		u32 kind = i < n ? 0 : i == n ? 1 : 3;

		if (!all && kind != rel)
			continue;
		FIELD(u32, buf, 0) = kind;
		FIELD(u32, buf, 4) = 48;
		FIELD(u16, buf, 30) = 1;
		FIELD(u64, buf, 32) = i < n ? 1ULL << i : mask;
		buf += 48;
	}
	if (all || rel == 4) {
		FIELD(u32, buf, 0) = 4;
		FIELD(u32, buf, 4) = 80;
		FIELD(u16, buf, 8) = FIELD(u16, buf, 10) = 1;
		buf[32] = buf[33] = n;
		FIELD(u64, buf, 72) = mask;
	}
	return 1;
}

static W BOOL IsWow64Process(HANDLE h, BOOL *r) { *r = 0; return 1; }
static W u32 GetActiveProcessorCount(u16 group) { return group == 0 || group == 0xffff ? processors() : 0; }

static W BOOL
IsProcessorFeaturePresent(u32 f)
{
	/* What every x86-64 has: cmpxchg8b, MMX, SSE, rdtsc, PAE, SSE2. */
	return f == 2 || f == 3 || f == 6 || f == 8 || f == 9 || f == 10 ||
	    f == 12;
}

static W u32
GetSystemDirectoryA(char *buf, u32 room)
{
	static const char s[] = "C:\\Windows\\System32";

	return strlcpy(buf, s, room) < room ? sizeof(s) - 1 : sizeof(s);
}

static W u32
GetSystemDirectoryW(wc *buf, u32 room)
{
	static const char s[] = "C:\\Windows\\System32";

	return to16(s, sizeof(s), buf, room) <= room ? sizeof(s) - 1 :
	    sizeof(s);
}

static W u32
GetWindowsDirectoryA(char *buf, u32 room)
{
	static const char s[] = "C:\\Windows";

	if (room < sizeof(s))
		return sizeof(s);
	memcpy(buf, s, sizeof(s));
	return sizeof(s) - 1;
}

static W u32
GetWindowsDirectoryW(wc *buf, u32 room)
{
	static const char s[] = "C:\\Windows";

	return to16(s, sizeof(s), buf, room) <= room ? sizeof(s) - 1 :
	    sizeof(s);
}

static W u32 SetErrorMode(u32 m) { return 0; }
static W u32 GetErrorMode(void) { return 0; }
static W u32 GetLastError(void) { return last_error; }
static W void SetLastError(u32 e) { last_error = e; }
static W BOOL IsDebuggerPresent(void) { return 0; }
static W void OutputDebugStringA(const char *s) { TRACE("debug: %s", s); }
static W void OutputDebugStringW(const wc *s) { }

static W HANDLE
no_snapshot(u32 flags, u32 pid)
{
	last_error = ERROR_NOT_SUPPORTED;
	return INVALID;
}

/* The host owns the drive namespace, including device aliases. */
static W BOOL
DefineDosDeviceW(u32 flags, const wc *name, const wc *target)
{
	if (!name || !*name || (flags & ~15u) || (!target && !(flags & 2)))
		return fail(ERROR_INVALID_PARAMETER);
	return fail(ERROR_ACCESS_DENIED);
}

/* There is no installed Windows SKU. PRODUCT_UNDEFINED and FALSE. */
static W BOOL
GetProductInfo(u32 major, u32 minor, u32 sp, u32 rev, u32 *out)
{
	if (!out)
		return fail(ERROR_INVALID_PARAMETER);
	*out = 0;
	return 0;
}

/* No restart manager and hence no registered restart command. */
static W u32
GetApplicationRestartSettings(HANDLE process, wc *buf, u32 *size, u32 *flags)
{
	if (!size || !flags || process != INVALID)
		return 0x80070057;
	return 0x80070490;	/* ERROR_NOT_FOUND */
}

static W u32 RegisterApplicationRestart(const wc *cmd, u32 flags)
{ return flags & ~15u ? 0x80070057 : 0x80004005; }
static W u32 UnregisterApplicationRestart(void) { return 0x80004005; }

/* No process snapshot handles can be opened on this system. */
static W BOOL
process_entry(HANDLE snapshot, void *entry)
{
	return fail(ERROR_INVALID_HANDLE);
}

const struct export proc_exports[] = {
	{ "Process32FirstW", process_entry }, { "Process32NextW", process_entry },
	F(GetApplicationRestartSettings), F(RegisterApplicationRestart),
	F(UnregisterApplicationRestart),
	F(DefineDosDeviceW), F(GetProductInfo),
	F(GetCommandLineA), F(GetCommandLineW), F(GetEnvironmentVariableA),
	F(GetEnvironmentVariableW), F(SetEnvironmentVariableA),
	F(SetEnvironmentVariableW), F(GetEnvironmentStringsW),
	F(GetEnvironmentStringsA),
	{ "GetEnvironmentStrings", GetEnvironmentStringsA },
	F(FreeEnvironmentStringsW),
	{ "FreeEnvironmentStringsA", FreeEnvironmentStringsW },
	F(ExpandEnvironmentStringsA), F(ExpandEnvironmentStringsW),
	F(CreateProcessA), F(CreateProcessW), F(GetExitCodeProcess),
	F(TerminateProcess), F(OpenProcess), F(ExitProcess),
	F(GetCurrentProcess), F(GetCurrentProcessId),
	F(GetProcessId), F(GetProcessTimes),
	F(GetProcessAffinityMask), F(SetProcessAffinityMask),
	F(SetPriorityClass), F(GetPriorityClass),
	F(GetStartupInfoA),
	F(GetStartupInfoW), F(GetModuleHandleA), F(GetModuleHandleW),
	F(GetModuleHandleExA), F(GetModuleHandleExW), F(LoadLibraryA), F(LoadLibraryW),
	F(LoadLibraryExA), F(LoadLibraryExW), F(FreeLibrary), F(FreeLibraryAndExitThread),
	F(GetProcAddress), F(GetModuleFileNameA), F(GetModuleFileNameW),
	F(GetSystemInfo), { "GetNativeSystemInfo", GetSystemInfo },
	F(RtlGetVersion), F(VerSetConditionMask), F(VerifyVersionInfoW),
	F(GetLogicalProcessorInformationEx), F(GetVersion), F(GetVersionExA), F(GetVersionExW), F(IsWow64Process),
	F(GetActiveProcessorCount), F(IsProcessorFeaturePresent),
	F(GetSystemDirectoryA), F(GetSystemDirectoryW),
	F(GetWindowsDirectoryA), F(GetWindowsDirectoryW),
	{ "GetSystemWindowsDirectoryW", GetWindowsDirectoryW },
	F(SetErrorMode), F(GetErrorMode), F(GetLastError), F(SetLastError),
	{ "RtlGetLastWin32Error", GetLastError },
	F(IsDebuggerPresent), F(OutputDebugStringA), F(OutputDebugStringW),
	{ "CreateToolhelp32Snapshot", no_snapshot },
	END
};
