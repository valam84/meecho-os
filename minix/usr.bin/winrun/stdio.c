/*
 * The C run-time: files.  Descriptors are this system's own numbers and a
 * FILE wraps one of libc's.  In text mode a CR LF is read as LF; nothing is
 * added on writing, so that what a Windows program writes is a text file of
 * this system.
 */
#include "winrun.h"
#include <sys/stat.h>
#include <sys/wait.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define MAX_FD	1024

/*
 * FILE is 48 bytes long, and old programs index an array of three.  They
 * also read a character out of it themselves, unless the count says that
 * there is none and _filbuf() has to get the next one: it always does.
 *
 * Behind a FILE that is not one of the array Windows' msvcrt has a critical
 * section, and MinGW's own printf() takes it there without asking anybody.
 */
struct wfile {
	char *_ptr;
	int _cnt;
	FILE *f;		/* Windows: _base */
	pid_t pid;		/* _popen; _flag and _file */
	int spare[3];
	struct wfile *next;
};
_Static_assert(sizeof(struct wfile) == 48, "FILE has the size of Windows'");

static struct wfile iob[20];
static struct wfile *opened;
static char fd_text[MAX_FD] = { 1, 1, 1 };
static short held[MAX_FD];	/* a byte read too far, plus one */
static int fmode_, commode_;

#define TEXT(fd)	((fd) >= 0 && (fd) < MAX_FD && fd_text[fd])
#define SETTEXT(fd, t)	do { if ((fd) >= 0 && (fd) < MAX_FD)		\
				fd_text[fd] = (t) != 0, held[fd] = 0; } while (0)

static FILE *
H(struct wfile *w)
{
	if (w == NULL)
		unsupported("a file operation on NULL");
	if (w->f == NULL && w >= iob && w < iob + 3) {
		iob[0].f = stdin;
		iob[1].f = stdout;
		iob[2].f = stderr;
	}
	if (w->f == NULL)
		unsupported("a file operation on a closed file");
	return w->f;
}

static struct wfile *
wrap(FILE *f)
{
	struct wfile *w;

	if (f == NULL) {
		crt_fail();
		return NULL;
	}
	if ((w = calloc(1, sizeof(*w) + 40)) == NULL)
		die("out of memory");
	InitializeCriticalSection((u8 *)(w + 1));
	w->f = f;
	lock();
	w->next = opened;
	opened = w;
	unlock(NULL);
	return w;
}

/*
 * Not fflush(NULL): another thread may sleep in a read with its file locked,
 * and the program could never end.  Whoever has it for 50 ms keeps it.
 */
static void
flush_one(FILE *f)
{
	int i;

	for (i = 0; f != NULL && i < 50; i++) {
		if (ftrylockfile(f) == 0) {
			fflush(f);
			funlockfile(f);
			return;
		}
		if (running == 1)
			return;
		usleep(1000);
	}
}

void
flush_all(void)
{
	struct wfile *w;
	LOCKED;

	flush_one(stdout);
	flush_one(stderr);
	for (w = opened; w != NULL; w = w->next)
		flush_one(w->f);
}

/* ---- descriptors ---- */

/*
 * A descriptor the program opened.  It gets its handle at once: a child that
 * is started by _spawn() or CreateProcess() inherits it, under the same
 * number, unless _O_NOINHERIT (0x80) was asked for.
 */
static int
opened_fd(int fd, int how)
{
	if (fd > 2) {
		handle_of_fd(fd);
		object_of(handle_of_fd(fd), H_FILE)->inherit = !(how & 0x80);
	}
	return fd;
}

static W int
c_open(const char *name, int how, int mode)
{
	char *path = unix_path(name);
	int fd, m = how & 3;

	if (how & 8) m |= O_APPEND;
	if (how & 0x100) m |= O_CREAT;
	if (how & 0x200) m |= O_TRUNC;
	if (how & 0x400) m |= O_EXCL;
	fd = open(path, m | O_CLOEXEC | O_NOCTTY, (mode & 0200 ? 0666 : 0444));
	TRACE("open(%s, %#x) = %d", path, how, fd);
	if (fd < 0) {
		crt_fail();
		free(path);
		return -1;
	}
	SETTEXT(fd, how & 0x8000 ? 0 : how & 0x4000 ? 1 : !(fmode_ & 0x8000));
	opened_fd(fd, how);
	if (how & 0x40)				/* _O_TEMPORARY */
		object_of(handle_of_fd(fd), H_FILE)->path = path;
	else
		free(path);
	return fd;
}

static W int
c_wopen(const wc *name, int how, int mode)
{
	char *n = dup8(name);
	int r = c_open(n, how, mode);

	free(n);
	return r;
}

static W int c_sopen(const char *n, int how, int share, int mode)
{ return c_open(n, how, mode); }
static W int c_wsopen(const wc *n, int how, int share, int mode)
{ return c_wopen(n, how, mode); }
static W int c_sopen_s(int *fd, const char *n, int how, int share, int mode)
{ return (*fd = c_open(n, how, mode)) < 0 ? crt_errno : 0; }
static W int c_wsopen_s(int *fd, const wc *n, int how, int share, int mode)
{ return (*fd = c_wopen(n, how, mode)) < 0 ? crt_errno : 0; }
static W int c_creat(const char *n, int mode)
{ return c_open(n, 0x301, mode); }

static W int
c_close(int fd)
{
	SETTEXT(fd, 0);
	return close_fd(fd) == 0 ? 0 : crt_fail();
}

static W int
c_read(int fd, u8 *buf, u32 n)
{
	ssize_t r, i, k;
	u8 c;

	if (!TEXT(fd)) {
		r = read(fd, buf, n);
		return r < 0 ? crt_fail() : (int)r;
	}
	if (n == 0)
		return 0;
	do {
		r = 0;
		if (held[fd] != 0) {
			buf[r++] = held[fd] - 1;
			held[fd] = 0;
		}
		if (r < (ssize_t)n) {
			if ((k = read(fd, buf + r, n - r)) < 0 && r == 0)
				return crt_fail();
			r += k > 0 ? k : 0;
		}
		if (r == 0)
			return 0;
		if (buf[r - 1] == '\r' && read(fd, &c, 1) == 1) {
			if (c == '\n')
				buf[r - 1] = '\n';
			else
				held[fd] = c + 1;
		}
		for (i = k = 0; i < r; i++)
			if (buf[i] != '\r' || i + 1 == r || buf[i + 1] != '\n')
				buf[k++] = buf[i];
	} while (k == 0);
	return k;
}

static W int
c_write(int fd, const void *buf, u32 n)
{
	ssize_t r = write(fd, buf, n);

	return r < 0 ? crt_fail() : (int)r;
}

static W i64
c_lseeki64(int fd, i64 off, int whence)
{
	off_t r;

	if (fd >= 0 && fd < MAX_FD && held[fd] != 0) {
		off -= whence == SEEK_CUR;
		held[fd] = 0;
	}
	r = lseek(fd, off, whence);
	return r < 0 ? crt_fail() : r;
}
static W int c_lseek(int fd, int off, int whence)
{ return c_lseeki64(fd, off, whence); }
static W i64 c_telli64(int fd) { return c_lseeki64(fd, 0, SEEK_CUR); }

static W i64
c_filelengthi64(int fd)
{
	struct stat st;

	return fstat(fd, &st) != 0 ? crt_fail() : st.st_size;
}

static W int c_filelength(int fd) { return c_filelengthi64(fd); }

static W int
c_dup(int fd)
{
	int r = fcntl(fd, F_DUPFD_CLOEXEC, 3);

	if (r < 0)
		return crt_fail();
	SETTEXT(r, TEXT(fd));
	return opened_fd(r, 0);
}

static W int
c_dup2(int from, int to)
{
	flush_all();
	if (dup2(from, to) < 0)
		return crt_fail();
	if (to > 2)
		fcntl(to, F_SETFD, FD_CLOEXEC);
	SETTEXT(to, TEXT(from));
	opened_fd(to, 0);
	return 0;
}

static W int
c_pipe(int *fd, u32 size, int how)
{
	if (pipe2(fd, O_CLOEXEC) != 0)
		return crt_fail();
	SETTEXT(fd[0], !(how & 0x8000));
	SETTEXT(fd[1], !(how & 0x8000));
	opened_fd(fd[0], how);
	opened_fd(fd[1], how);
	return 0;
}

static W int
c_setmode(int fd, int how)
{
	int old = TEXT(fd) ? 0x4000 : 0x8000;

	if (fcntl(fd, F_GETFD) == -1)
		return crt_fail();
	SETTEXT(fd, !(how & 0x8000));
	return old;
}

static W int c_isatty(int fd) { return isatty(fd) ? 0x40 : 0; }
static W i64 c_get_osfhandle(int fd)
{ HANDLE h = handle_of_fd(fd); return h != NULL ? (i64)h : -1; }

static W int
c_open_osfhandle(i64 h, int how)
{
	int fd = fd_of((HANDLE)h);

	if (fd < 0) {
		crt_errno = 9;
		return -1;
	}
	SETTEXT(fd, how & 0x4000);
	return fd;
}
static W int c_commit(int fd)
{ return fsync(fd) == 0 || errno == EINVAL ? 0 : crt_fail(); }
static W int c_chsize_s(int fd, i64 n)
{ return ftruncate(fd, n) == 0 ? 0 : (crt_fail(), crt_errno); }
static W int c_chsize(int fd, int n)
{ return ftruncate(fd, n) == 0 ? 0 : crt_fail(); }
static W int c_locking(int fd, int mode, int n) { return 0; }

static W int *p_fmode(void) { return &fmode_; }
static W int *p_commode(void) { return &commode_; }
static W int set_fmode(int m) { fmode_ = m; return 0; }

/* ---- streams ---- */

static const char *
host_mode(const char *mode, int *text)
{
	static __thread char m[8];
	int k = 0, plus = 0, excl = 0;

	*text = !(fmode_ & 0x8000);
	for (; *mode && *mode != ','; mode++)
		switch (*mode) {
		case 'r': case 'w': case 'a': m[k++] = *mode; break;
		case '+': plus = 1; break;
		case 'x': excl = 1; break;
		case 'b': *text = 0; break;
		case 't': *text = 1; break;
		}
	if (k != 1)
		k = 0, m[k++] = 'r';
	if (plus)
		m[k++] = '+';
	if (excl)
		m[k++] = 'x';
	m[k++] = 'e';
	m[k] = '\0';
	return m;
}

static W struct wfile *
c_fopen(const char *name, const char *mode)
{
	int text;
	const char *m = host_mode(mode, &text);
	char *path = unix_path(name);
	FILE *f = fopen(path, m);

	TRACE("fopen(%s, %s) = %p", path, mode, f);
	free(path);
	if (f != NULL) {
		SETTEXT(fileno(f), text);
		opened_fd(fileno(f), strchr(mode, 'N') != NULL ? 0x80 : 0);
	}
	return wrap(f);
}

static W struct wfile *
c_wfopen(const wc *name, const wc *mode)
{
	char *n = dup8(name), *m = dup8(mode);
	struct wfile *w = c_fopen(n, m);

	free(n);
	free(m);
	return w;
}
static W struct wfile *c_fsopen(const char *n, const char *m, int share)
{ return c_fopen(n, m); }
static W struct wfile *c_wfsopen(const wc *n, const wc *m, int share)
{ return c_wfopen(n, m); }
static W int c_fopen_s(struct wfile **w, const char *n, const char *m)
{ return (*w = c_fopen(n, m)) != NULL ? 0 : crt_errno; }
static W int c_wfopen_s(struct wfile **w, const wc *n, const wc *m)
{ return (*w = c_wfopen(n, m)) != NULL ? 0 : crt_errno; }

static W struct wfile *
c_freopen(const char *name, const char *mode, struct wfile *w)
{
	int text;
	const char *m = host_mode(mode, &text);
	char *path = name != NULL ? unix_path(name) : NULL;
	FILE *f = freopen(path, m, H(w));

	free(path);
	if (f == NULL) {
		crt_fail();
		w->f = NULL;
		return NULL;
	}
	if (fileno(f) <= 2)
		fcntl(fileno(f), F_SETFD, 0);
	SETTEXT(fileno(f), text);
	w->f = f;
	return w;
}

static W struct wfile *
c_fdopen(int fd, const char *mode)
{
	int text;
	const char *m = host_mode(mode, &text);
	FILE *f = fdopen(fd, m);

	if (f != NULL && strpbrk(mode, "bt") != NULL)
		SETTEXT(fd, text);
	return wrap(f);
}

static W int
c_fclose(struct wfile *w)
{
	struct wfile **p;
	FILE *f = H(w);
	int fd = fileno(f), r;

	/* The number must not go to another thread's file before its handle
	 * is gone; the slow part comes first. */
	(void)fflush(f);
	lock();
	SETTEXT(fd, 0);
	r = fclose(f);
	forget_fd(fd);
	w->f = NULL;
	for (p = &opened; *p != NULL; p = &(*p)->next)
		if (*p == w) {
			*p = w->next;
			free(w);
			break;
		}
	unlock(NULL);
	return r != 0 ? crt_fail() : 0;
}

static W int
c_fflush(struct wfile *w)
{
	if (w == NULL)
		return flush_all(), 0;
	return fflush(H(w)) == 0 ? 0 : crt_fail();
}

static int
get(FILE *f, int text)
{
	int c = getc(f), d;

	if (c == '\r' && text) {
		if ((d = getc(f)) == '\n')
			return d;
		if (d != EOF)
			ungetc(d, f);
	}
	return c;
}

static W int c_fgetc(struct wfile *w)
{ FILE *f = H(w); return get(f, TEXT(fileno(f))); }
static W int c_getchar(void) { return c_fgetc(&iob[0]); }
static W int c_filbuf(struct wfile *w) { w->_cnt = 0; return c_fgetc(w); }
static W int
c_flsbuf(int c, struct wfile *w)
{
	w->_cnt = 0;
	return putc(c, H(w));
}

static W u16
c_fgetwc(struct wfile *w)
{
	char b[4];
	wc c[2];
	int n = 0, more, ch = c_fgetc(w);

	if (ch < 0)
		return 0xffff;
	b[n++] = ch;
	more = ch >= 0xf0 ? 3 : ch >= 0xe0 ? 2 : ch >= 0xc0 ? 1 : 0;
	while (more-- > 0 && (ch = c_fgetc(w)) >= 0)
		b[n++] = ch;
	/* One unit is all there is room for: see mbrtowc() in crt.c. */
	return to16(b, n, c, 2) == 1 ? c[0] : 0xfffd;
}
static W int c_ungetc(int c, struct wfile *w) { return ungetc(c, H(w)); }

static W char *
c_fgets(char *s, int n, struct wfile *w)
{
	FILE *f = H(w);
	int text = TEXT(fileno(f)), c = 0, i = 0;

	while (i < n - 1 && c != '\n' && (c = get(f, text)) != EOF)
		s[i++] = c;
	if (i == 0 || (c == EOF && ferror(f)))
		return NULL;
	s[i] = '\0';
	return s;
}

static W u64
c_fread(void *p, u64 size, u64 n, struct wfile *w)
{
	FILE *f = H(w);
	u64 total = size * n, i;
	int c;

	if (!TEXT(fileno(f)))
		return fread(p, size, n, f);
	if (total == 0)
		return 0;
	for (i = 0; i < total && (c = get(f, 1)) != EOF; i++)
		((u8 *)p)[i] = c;
	return i / size;
}

static W u64 c_fwrite(const void *p, u64 size, u64 n, struct wfile *w)
{ u64 r = fwrite(p, size, n, H(w)); if (r < n) crt_fail(); return r; }
static W int c_fputc(int c, struct wfile *w) { return putc(c, H(w)); }
static W int c_putchar(int c) { return putc(c, H(&iob[1])); }
static W int c_fputs(const char *s, struct wfile *w) { return fputs(s, H(w)); }
static W int c_puts(const char *s) { (void)H(&iob[1]); return puts(s); }

static W int
c_fputws(const wc *s, struct wfile *w)
{
	char *n = dup8(s);
	int r = fputs(n, H(w));

	free(n);
	return r;
}

static W u16
c_fputwc(wc c, struct wfile *w)
{
	char b[4];

	return fwrite(b, to8(&c, 1, b, 4), 1, H(w)) == 1 ? c : 0xffff;
}

static W int c_feof(struct wfile *w) { return feof(H(w)); }
static W int c_ferror(struct wfile *w) { return ferror(H(w)); }
static W void c_clearerr(struct wfile *w) { clearerr(H(w)); }
static W int c_fileno(struct wfile *w) { return fileno(H(w)); }
static W int c_fseeki64(struct wfile *w, i64 off, int whence)
{ return fseeko(H(w), off, whence) == 0 ? 0 : crt_fail(); }
static W int c_fseek(struct wfile *w, int off, int whence)
{ return c_fseeki64(w, off, whence); }
static W i64 c_ftelli64(struct wfile *w)
{ off_t r = ftello(H(w)); return r < 0 ? crt_fail() : r; }
static W int c_ftell(struct wfile *w) { return c_ftelli64(w); }
static W void c_rewind(struct wfile *w) { rewind(H(w)); }
static W int c_fgetpos(struct wfile *w, i64 *pos)
{ return (*pos = c_ftelli64(w)) < 0 ? -1 : 0; }
static W int c_fsetpos(struct wfile *w, const i64 *pos)
{ return c_fseeki64(w, *pos, SEEK_SET); }

static W int
c_setvbuf(struct wfile *w, char *buf, int mode, u64 n)
{
	/* _IOFBF 0, _IONBF 4, _IOLBF 0x40, which Windows treats as full. */
	return setvbuf(H(w), NULL, mode == 4 ? _IONBF : mode == 0x40 ? _IOLBF :
	    _IOFBF, n) != 0;
}
static W void c_setbuf(struct wfile *w, char *buf)
{ setvbuf(H(w), NULL, buf == NULL ? _IONBF : _IOFBF, 512); }

static W struct wfile *c_iob_func(void) { return iob; }
static W struct wfile *c_acrt_iob_func(u32 i) { return &iob[i]; }
static W void c_lock_file(struct wfile *w) { flockfile(H(w)); }
static W void c_unlock_file(struct wfile *w) { funlockfile(H(w)); }

static W struct wfile *
c_tmpfile(void)
{
	return wrap(tmpfile());
}

static W char *
c_tmpnam(char *buf)
{
	static __thread char own[64];

	snprintf(buf = buf != NULL ? buf : own, 40, "C:\\tmp\\s%x.%x",
	    getpid(), arc4random() & 0xffffff);
	return buf;
}

static W char *
c_mktemp(char *t)
{
	char *x = t + strlen(t);
	char *path;
	struct stat st;
	int tries, i;

	for (tries = 0; tries < 100; tries++) {
		for (i = 1; i <= 6 && x - i >= t; i++)
			x[-i] = 'a' + arc4random_uniform(26);
		path = unix_path(t);
		i = lstat(path, &st);
		free(path);
		if (i != 0)
			return t;
	}
	crt_errno = 17;
	return NULL;
}

/* ---- other programs; the shell is this system's ---- */

static pid_t
shell(const char *command, const int fds[3])
{
	char *argv[] = { __UNCONST("sh"), __UNCONST("-c"),
	    __UNCONST(command), NULL };

	return spawn("/bin/sh", NULL, argv, fds, NULL, 0);
}

static int
wait_for(pid_t pid)
{
	struct object o;

	memset(&o, 0, sizeof(o));
	o.pid = pid;
	reap(&o, 1);
	return o.status;
}

static W int
c_system(const char *command)
{
	pid_t pid;

	if (command == NULL)
		return 1;
	pid = shell(command, NULL);
	return pid < 0 ? crt_fail() : wait_for(pid);
}

static W struct wfile *
c_popen(const char *command, const char *mode)
{
	int fd[2], reads = *mode == 'r', fds[3] = { 0, 1, 2 };
	struct wfile *w;
	pid_t pid;

	if (pipe2(fd, O_CLOEXEC) != 0)
		return crt_fail(), NULL;
	fds[reads] = fd[reads];
	pid = shell(command, fds);
	close(fd[reads]);
	if (pid < 0) {
		crt_fail();
		close(fd[!reads]);
		return NULL;
	}
	SETTEXT(fd[!reads], strchr(mode, 'b') == NULL);
	w = wrap(fdopen(fd[!reads], reads ? "r" : "w"));
	w->pid = pid;
	return w;
}

static W int
c_pclose(struct wfile *w)
{
	pid_t pid = w->pid;

	c_fclose(w);
	return wait_for(pid);
}

/*
 * Windows puts the arguments together with nothing but a space between them,
 * and the program has quoted what needs it.
 */
static pid_t
spawn_joined(const char *path, char **argv)
{
	size_t n = 1;
	char *line, **split;
	pid_t pid;
	int i;

	for (i = 0; argv[i] != NULL; i++)
		n += strlen(argv[i]) + 1;
	if ((line = malloc(n)) == NULL)
		die("out of memory");
	*line = '\0';
	for (i = 0; argv[i] != NULL; i++) {
		if (i > 0)
			strcat(line, " ");
		strcat(line, argv[i]);
	}
	split = split_command_line(line, NULL);
	if (split[0] == NULL)
		split[0] = strdup(path);
	pid = spawn(path, line, split, NULL, NULL, 1);
	free(split[0]);
	free(split);
	free(line);
	return pid;
}

static W i64
c_spawnve(int mode, const char *name, char **argv, char **env)
{
	char *path = search_program(name, "");
	struct object *o;
	pid_t pid;

	if (path == NULL) {
		crt_errno = 2;
		return -1;
	}
	use_environment(env);
	pid = spawn_joined(path, argv);
	use_environment(NULL);
	free(path);
	if (pid < 0)
		return crt_fail();
	if (mode == 2)				/* _P_OVERLAY */
		leave(wait_for(pid));
	if (mode == 0)				/* _P_WAIT */
		return wait_for(pid);
	o = new_object(H_PROCESS);
	o->pid = pid;
	return (i64)new_handle(o);
}
static W i64 c_spawnv(int mode, const char *name, char **argv)
{ return c_spawnve(mode, name, argv, NULL); }

static W i64
c_spawnvp(int mode, const char *name, char **argv)
{
	char *path = search_program(name, NULL), *w;
	i64 r;

	if (path == NULL) {
		crt_errno = 2;
		return -1;
	}
	w = win_path(path);
	free(path);
	r = c_spawnve(mode, w, argv, NULL);
	free(w);
	return r;
}
static W i64 c_execvp(const char *name, char **argv)
{ return c_spawnvp(2, name, argv); }
static W i64 c_execv(const char *name, char **argv)
{ return c_spawnv(2, name, argv); }
static W i64 c_execve(const char *name, char **argv, char **env)
{ return c_spawnve(2, name, argv, env); }

/* The kind with the arguments one by one, up to a NULL. */
#define LIST(first)							\
	char *argv[256];						\
	int n = 0;							\
	__builtin_ms_va_list ap;					\
									\
	argv[n] = __UNCONST(first);					\
	__builtin_ms_va_start(ap, first);				\
	while (argv[n] != NULL && n < 255)				\
		argv[++n] = __builtin_va_arg(ap, char *);		\
	argv[n] = NULL;							\
	__builtin_ms_va_end(ap)

static W i64
c_spawnl(int mode, const char *name, const char *arg, ...)
{
	LIST(arg);
	return c_spawnv(mode, name, argv);
}

static W i64
c_spawnlp(int mode, const char *name, const char *arg, ...)
{
	LIST(arg);
	return c_spawnvp(mode, name, argv);
}

static W i64
c_execl(const char *name, const char *arg, ...)
{
	LIST(arg);
	return c_spawnv(2, name, argv);
}

static W i64
c_execlp(const char *name, const char *arg, ...)
{
	LIST(arg);
	return c_spawnvp(2, name, argv);
}

/* ---- printf and scanf ---- */

static void
put_file(void *to, const char *s, size_t n)
{
	fwrite(s, 1, n, to);
}

static W int c_vfprintf(struct wfile *w, const char *f, ms_va ap)
{
	int r;

	/* One call's text stays together. */
	flockfile(H(w));
	r = format(put_file, H(w), f, ap, 0);
	funlockfile(H(w));
	return r;
}

#define VA(call)							\
	__builtin_ms_va_list ap;					\
	int r;								\
									\
	__builtin_ms_va_start(ap, f);					\
	r = call;							\
	__builtin_ms_va_end(ap);					\
	return r

static W int c_fprintf(struct wfile *w, const char *f, ...)
{ VA(format(put_file, H(w), f, ap, 0)); }
static W int c_printf(const char *f, ...)
{ VA(format(put_file, H(&iob[1]), f, ap, 0)); }
static W int c_vprintf(const char *f, ms_va ap)
{ return format(put_file, H(&iob[1]), f, ap, 0); }

/* The old rule: no null if there is no room for it, -1 if it was cut. */
static W int
c_vsnprintf(char *p, u64 room, const char *f, ms_va ap)
{
	int n = format_buffer(NULL, 0, f, ap, 0);
	char *t;

	if (p == NULL || (u64)n < room)
		return p == NULL ? n : format_buffer(p, room, f, ap, 0);
	if ((t = malloc(n + 1)) == NULL)
		die("out of memory");
	format_buffer(t, n + 1, f, ap, 0);
	memcpy(p, t, room);
	free(t);
	return (u64)n == room ? n : -1;
}
static W int c_snprintf(char *p, u64 room, const char *f, ...)
{ VA(c_vsnprintf(p, room, f, ap)); }
static W int c_vsprintf(char *p, const char *f, ms_va ap)
{ return format_buffer(p, INT_MAX, f, ap, 0); }
static W int c_sprintf(char *p, const char *f, ...)
{ VA(format_buffer(p, INT_MAX, f, ap, 0)); }
static W int c_vscprintf(const char *f, ms_va ap)
{ return format_buffer(NULL, 0, f, ap, 0); }
static W int c_scprintf(const char *f, ...)
{ VA(format_buffer(NULL, 0, f, ap, 0)); }
static W int c_sscanf(const char *s, const char *f, ...)
{ VA(scan(s, f, ap)); }

/* A wide format, turned to UTF-8, and its result turned back. */
static int
format16(wc *p, u64 room, const wc *f, ms_va ap, int wide, int standard)
{
	char *f8 = dup8(f), *t;
	int n = format_buffer(NULL, 0, f8, ap, wide), len;

	if ((t = malloc(n + 1)) == NULL)
		die("out of memory");
	format_buffer(t, n + 1, f8, ap, wide);
	len = to16(t, n + 1, NULL, 0) - 1;
	if (room > 0) {
		to16(t, n + 1, p, room);
		if ((u64)len >= room)
			p[room - 1] = 0;
	}
	free(f8);
	free(t);
	return (u64)len < room || standard || p == NULL ? len : -1;
}

static int
print16(struct wfile *w, const wc *f, ms_va ap, int wide)
{
	char *f8 = dup8(f);
	int r = format(put_file, H(w), f8, ap, wide);

	free(f8);
	return r;
}
static W int c_wprintf(const wc *f, ...)
{ VA(print16(&iob[1], f, ap, 1)); }
static W int c_fwprintf(struct wfile *w, const wc *f, ...)
{ VA(print16(w, f, ap, 1)); }
static W int c_vfwprintf(struct wfile *w, const wc *f, ms_va ap)
{ return print16(w, f, ap, 1); }
static W int c_vsnwprintf(wc *p, u64 room, const wc *f, ms_va ap)
{ return format16(p, room, f, ap, 1, 0); }
static W int c_snwprintf(wc *p, u64 room, const wc *f, ...)
{ VA(format16(p, room, f, ap, 1, 0)); }

/* The universal run-time's: options, then the C library's arguments. */
static W int
common_vfprintf(u64 opt, struct wfile *w, const char *f, void *loc, ms_va ap)
{
	return format(put_file, H(w), f, ap, 0);
}
static W int
common_vfwprintf(u64 opt, struct wfile *w, const wc *f, void *loc, ms_va ap)
{
	return print16(w, f, ap, (opt & 4) != 0);
}
static W int
common_vsprintf(u64 opt, char *p, u64 room, const char *f, void *loc, ms_va ap)
{
	int n;

	if (opt & 1)
		return c_vsnprintf(p, room, f, ap);
	n = format_buffer(p, p != NULL ? room : 0, f, ap, 0);
	return (opt & 2) || p == NULL || (u64)n < room ? n : -1;
}
static W int
common_vswprintf(u64 opt, wc *p, u64 room, const wc *f, void *loc, ms_va ap)
{
	return format16(p, p != NULL ? room : 0, f, ap, (opt & 4) != 0,
	    (opt & 2) != 0);
}
static W int
common_vsprintf_s(u64 opt, char *p, u64 room, const char *f, void *loc,
    ms_va ap)
{
	int n = format_buffer(p, room, f, ap, 0);

	if ((u64)n < room)
		return n;
	if (room > 0)
		p[0] = '\0';
	crt_errno = 34;
	return -1;
}
static W int
common_vsnprintf_s(u64 opt, char *p, u64 room, u64 most, const char *f,
    void *loc, ms_va ap)
{
	u64 use = most < room ? most + 1 : room;
	int n = format_buffer(p, use, f, ap, 0);

	return (u64)n < use ? n : -1;
}
static W int
common_vsscanf(u64 opt, const char *s, u64 n, const char *f, void *loc,
    ms_va ap)
{
	return scan(s, f, ap);
}

/* fscanf by lines: what a line does not satisfy, the next one may. */
static W int
common_vfscanf(u64 opt, struct wfile *w, const char *f, void *loc, ms_va ap)
{
	unsupported("fscanf");
}

/* ---- file names ---- */

static void
put_stat(u8 *out, const struct stat *st, int size64)
{
	memset(out, 0, size64 ? 56 : 48);
	FIELD(u32, out, 0) = FIELD(u32, out, 16) = S_ISREG(st->st_mode) ||
	    S_ISDIR(st->st_mode) ? 2 : (u32)st->st_rdev;
	FIELD(u16, out, 4) = st->st_ino;
	FIELD(u16, out, 6) = st->st_mode;
	FIELD(u16, out, 8) = st->st_nlink;
	if (size64) {
		FIELD(i64, out, 24) = st->st_size;
		FIELD(i64, out, 32) = st->st_atime;
		FIELD(i64, out, 40) = st->st_mtime;
		FIELD(i64, out, 48) = st->st_ctime;
	} else {
		FIELD(u32, out, 20) = st->st_size;
		FIELD(i64, out, 24) = st->st_atime;
		FIELD(i64, out, 32) = st->st_mtime;
		FIELD(i64, out, 40) = st->st_ctime;
	}
}

static int
do_stat(const char *name, u8 *out, int size64)
{
	char *path = unix_path(name);
	struct stat st;
	int r = stat(path, &st);

	free(path);
	if (r != 0)
		return crt_fail();
	put_stat(out, &st, size64);
	return 0;
}

static int
do_fstat(int fd, u8 *out, int size64)
{
	struct stat st;

	if (fstat(fd, &st) != 0)
		return crt_fail();
	put_stat(out, &st, size64);
	return 0;
}

static int
do_wstat(const wc *name, u8 *out, int size64)
{
	char *n = dup8(name);
	int r = do_stat(n, out, size64);

	free(n);
	return r;
}
static W int c_stat64(const char *n, u8 *o) { return do_stat(n, o, 1); }
static W int c_stat64i32(const char *n, u8 *o) { return do_stat(n, o, 0); }
static W int c_wstat64(const wc *n, u8 *o) { return do_wstat(n, o, 1); }
static W int c_wstat64i32(const wc *n, u8 *o) { return do_wstat(n, o, 0); }
static W int c_fstat64(int fd, u8 *o) { return do_fstat(fd, o, 1); }
static W int c_fstat64i32(int fd, u8 *o) { return do_fstat(fd, o, 0); }

/* NAME(p): what to do with this system's path p; both name widths. */
#define ON_PATH(fn, args, use)						\
static W int								\
c_##fn args								\
{									\
	char *p = unix_path(name);					\
	int r = use;							\
									\
	free(p);							\
	return r == 0 ? 0 : crt_fail();					\
}
#define ON_WPATH(fn, args, call)					\
static W int								\
c_w##fn args								\
{									\
	char *n = dup8(name);						\
	int r = call;							\
									\
	free(n);							\
	return r;							\
}
ON_PATH(access, (const char *name, int how), access(p, how & 6))
ON_WPATH(access, (const wc *name, int how), c_access(n, how))
ON_PATH(chdir, (const char *name), chdir(p))
ON_WPATH(chdir, (const wc *name), c_chdir(n))
ON_PATH(mkdir, (const char *name), mkdir(p, 0777))
ON_WPATH(mkdir, (const wc *name), c_mkdir(n))
ON_PATH(rmdir, (const char *name), rmdir(p))
ON_WPATH(rmdir, (const wc *name), c_rmdir(n))
ON_PATH(unlink, (const char *name), unlink(p))
ON_WPATH(unlink, (const wc *name), c_unlink(n))
ON_PATH(chmod, (const char *name, int mode),
    chmod(p, mode & 0200 ? 0666 | (mode & 0111) : 0444 | (mode & 0111)))
ON_WPATH(chmod, (const wc *name, int mode), c_chmod(n, mode))

static W int
c_rename(const char *from, const char *to)
{
	char *a = unix_path(from), *b = unix_path(to);
	struct stat x, y;
	int r;

	/* Windows does not replace a file that is there. */
	if (lstat(a, &x) == 0 && lstat(b, &y) == 0 &&
	    (x.st_ino != y.st_ino || x.st_dev != y.st_dev)) {
		errno = EEXIST;
		r = -1;
	} else
		r = rename(a, b);
	free(a);
	free(b);
	return r == 0 ? 0 : crt_fail();
}

static W int
c_wrename(const wc *from, const wc *to)
{
	char *a = dup8(from), *b = dup8(to);
	int r = c_rename(a, b);

	free(a);
	free(b);
	return r;
}
static W int c_umask(int m) { return umask(m); }

static W char *
c_getcwd(char *buf, int room)
{
	char *p = full_path(".");
	size_t n = strlen(p) + 1;

	if (buf == NULL && (buf = w_alloc(n > (size_t)room ? n : (size_t)room,
	    0)) == NULL)
		die("out of memory");
	else if (n > (size_t)room && room > 0) {
		free(p);
		crt_errno = 34;
		return NULL;
	}
	memcpy(buf, p, n);
	free(p);
	return buf;
}

static W wc *
c_wgetcwd(wc *buf, int room)
{
	char *p = full_path(".");
	size_t n = to16(p, strlen(p) + 1, NULL, 0);

	if (buf == NULL)
		buf = w_alloc((n > (size_t)room ? n : (size_t)room) * 2, 0);
	else if (n > (size_t)room) {
		free(p);
		crt_errno = 34;
		return NULL;
	}
	to16(p, strlen(p) + 1, buf, n);
	free(p);
	return buf;
}
static W int c_getdrive(void) { return 3; }

static W char *
c_fullpath(char *buf, const char *name, u64 room)
{
	char *p = full_path(name);
	size_t n = strlen(p) + 1;

	if (buf == NULL)
		buf = w_alloc(n, 0);
	else if (n > room) {
		free(p);
		crt_errno = 34;
		return NULL;
	}
	memcpy(buf, p, n);
	free(p);
	return buf;
}

static W wc *
c_wfullpath(wc *buf, const wc *name, u64 room)
{
	char *n8 = dup8(name), *p = full_path(n8);
	size_t n = to16(p, strlen(p) + 1, NULL, 0);

	if (buf == NULL)
		buf = w_alloc(n * 2, 0), room = n;
	if (n > room)
		crt_errno = 34, buf = NULL;
	else
		to16(p, strlen(p) + 1, buf, n);
	free(n8);
	free(p);
	return buf;
}

/* struct _finddata64_t, and the one with a 32-bit size. */
static int
put_found(struct finder *f, u8 *out, int size64)
{
	struct stat st;
	const char *name = find_next(f, &st);

	if (name == NULL) {
		crt_errno = 2;
		return -1;
	}
	FIELD(u32, out, 0) = attributes_of(&st);
	FIELD(i64, out, 8) = st.st_ctime;
	FIELD(i64, out, 16) = st.st_atime;
	FIELD(i64, out, 24) = st.st_mtime;
	if (size64)
		FIELD(i64, out, 32) = st.st_size;
	else
		FIELD(u32, out, 32) = st.st_size;
	strlcpy((char *)out + (size64 ? 40 : 36), name, 260);
	return 0;
}

static i64
do_findfirst(const char *pattern, u8 *out, int size64)
{
	struct finder *f = find_open(pattern);
	struct object *o;

	if (f == NULL) {
		crt_errno = 2;
		return -1;
	}
	if (put_found(f, out, size64) != 0) {
		last_error = ERROR_FILE_NOT_FOUND;
		find_close(f);
		return -1;
	}
	o = new_object(H_FIND);
	o->find = f;
	return (i64)new_handle(o);
}

static int
do_findnext(i64 h, u8 *out, int size64)
{
	struct object *o = object_of((HANDLE)h, H_FIND);

	if (o == NULL) {
		crt_errno = 22;
		return -1;
	}
	return put_found(o->find, out, size64);
}
static W i64 c_findfirst64(const char *p, u8 *o) { return do_findfirst(p, o, 1); }
static W i64 c_findfirst64i32(const char *p, u8 *o) { return do_findfirst(p, o, 0); }
static W int c_findnext64(i64 h, u8 *o) { return do_findnext(h, o, 1); }
static W int c_findnext64i32(i64 h, u8 *o) { return do_findnext(h, o, 0); }
static W int c_findclose(i64 h) { return close_handle((HANDLE)h) ? 0 : -1; }

/* struct __utimbuf64: two times */
static W int
c_futime64(int fd, const i64 *t)
{
	struct timespec ts[2];

	clock_gettime(CLOCK_REALTIME, &ts[0]);
	ts[1] = ts[0];
	if (t != NULL) {
		ts[0].tv_sec = t[0], ts[1].tv_sec = t[1];
		ts[0].tv_nsec = ts[1].tv_nsec = 0;
	}
	return futimens(fd, ts) == 0 ? 0 : crt_fail();
}

static W int
c_utime64(const char *name, const i64 *t)
{
	char *p = unix_path(name);
	int fd = open(p, O_RDONLY | O_CLOEXEC), r;

	free(p);
	if (fd < 0)
		return crt_fail();
	r = c_futime64(fd, t);
	close(fd);
	return r;
}

/* ---- one key at a time ---- */

static int
one_key(int echo)
{
	struct termios old, t;
	int tty = tcgetattr(0, &old) == 0;
	u8 c;
	ssize_t r;

	fflush(stdout);
	if (tty) {
		t = old;
		t.c_lflag &= ~(ICANON | ECHO);
		if (echo)
			t.c_lflag |= ECHO;
		t.c_cc[VMIN] = 1;
		t.c_cc[VTIME] = 0;
		tcsetattr(0, TCSADRAIN, &t);
	}
	r = read(0, &c, 1);
	if (tty)
		tcsetattr(0, TCSADRAIN, &old);
	return r == 1 ? c == '\n' ? '\r' : c : EOF;
}
static W int c_getch(void) { return one_key(0); }
static W int c_getche(void) { return one_key(1); }

static W int
c_kbhit(void)
{
	struct pollfd p = { 0, POLLIN, 0 };

	return poll(&p, 1, 0) > 0;
}

#define U(name)		{ "_" #name, c_##name }	/* with an underscore */
#define B(name)		U(name), C(name)	/* with and without */

const struct export stdio_exports[] = {
	B(open), U(wopen), U(sopen), U(wsopen), U(sopen_s), U(wsopen_s),
	B(creat), B(close), B(read), B(write), B(lseek), U(lseeki64),
	U(telli64), U(filelengthi64), B(dup), B(dup2), U(pipe), U(setmode),
	{ "setmode", c_setmode }, B(isatty), U(get_osfhandle),
	U(open_osfhandle), U(commit), U(chsize), U(chsize_s), U(locking),
	C(fopen), U(wfopen), U(fsopen), U(wfsopen), C(fopen_s), U(wfopen_s),
	C(freopen), B(fdopen), C(fclose), C(fflush), C(fgetc),
	{ "getc", c_fgetc }, { "_fgetc_nolock", c_fgetc }, C(getchar),
	C(ungetc), C(fgets), C(fread), { "_fread_nolock", c_fread }, C(fwrite),
	{ "_fwrite_nolock", c_fwrite }, C(fputc), { "putc", c_fputc },
	C(putchar), C(fputs), C(puts), C(fputws), C(fputwc),
	{ "putwc", c_fputwc }, C(feof), C(ferror), C(clearerr), B(fileno),
	C(fseek), U(fseeki64), C(ftell), U(ftelli64), C(rewind), C(fgetpos),
	C(fsetpos), C(setvbuf), C(setbuf), { "__iob_func", c_iob_func },
	{ "__acrt_iob_func", c_acrt_iob_func }, { "_iob", iob },
	U(lock_file), U(unlock_file), C(tmpfile), C(tmpnam),
	U(mktemp), C(system), U(popen), U(pclose), U(spawnve), U(spawnv),
	U(spawnvp), B(execvp), B(execv), B(execve), B(spawnl), B(spawnlp),
	B(execl), B(execlp), U(filelength), U(filbuf), U(flsbuf), C(fgetwc),
	{ "getwc", c_fgetwc },
	C(vfprintf), C(fprintf), C(printf), C(vprintf), U(vsnprintf),
	U(snprintf), C(vsprintf), C(sprintf), U(vscprintf), U(scprintf),
	C(sscanf), C(wprintf), C(fwprintf), C(vfwprintf), U(vsnwprintf),
	U(snwprintf),
	{ "__stdio_common_vfprintf", common_vfprintf },
	{ "__stdio_common_vfprintf_s", common_vfprintf },
	{ "__stdio_common_vfwprintf", common_vfwprintf },
	{ "__stdio_common_vsprintf", common_vsprintf },
	{ "__stdio_common_vswprintf", common_vswprintf },
	{ "__stdio_common_vsprintf_s", common_vsprintf_s },
	{ "__stdio_common_vsnprintf_s", common_vsnprintf_s },
	{ "__stdio_common_vsscanf", common_vsscanf },
	{ "__stdio_common_vfscanf", common_vfscanf },
	U(stat64), U(stat64i32), U(wstat64), U(wstat64i32), U(fstat64),
	U(fstat64i32), B(access), U(waccess), B(chdir), U(wchdir), B(mkdir),
	U(wmkdir), B(rmdir), U(wrmdir), B(unlink), U(wunlink),
	{ "remove", c_unlink }, { "_wremove", c_wunlink }, B(chmod),
	U(wchmod), C(rename), U(wrename), B(umask), B(getcwd), U(wgetcwd),
	U(getdrive), U(fullpath), U(wfullpath), U(findfirst64),
	U(findfirst64i32), U(findnext64), U(findnext64i32), U(findclose),
	U(futime64), U(utime64), U(getch), U(getche), U(kbhit),
	{ "__p__fmode", p_fmode }, { "__p__commode", p_commode },
	{ "_set_fmode", set_fmode }, { "_fmode", &fmode_ }, { "_commode", &commode_ },
	END
};
