/*
 * winrun: runs a 64-bit Windows program as an ordinary process.
 *
 * VFS hands a file that starts with "MZ" to this program the way it hands a
 * script to its interpreter.  winrun puts the PE image and the DLLs that lie
 * beside it into its own memory and gives the program MEECHO's own versions
 * of the system DLLs listed in pe.c.
 * A thread of the program is one of the system's (thread.c).
 * The code runs on the processor directly; nothing is emulated, and the
 * kernel knows nothing of Windows but the GS register.
 *
 * Written from Microsoft's documentation and the MinGW-w64 headers, and
 * checked with programs of our own.  Do not bring code from Wine or ReactOS
 * here: their licences are not this tree's.
 */
#ifndef WINRUN_H
#define WINRUN_H

#include <sys/types.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t i64;
typedef u16 wc;			/* a Windows wide character: UTF-16 */
typedef void *HANDLE;
typedef int BOOL;

#define W	__attribute__((ms_abi, force_align_arg_pointer))
#define INVALID	((HANDLE)(intptr_t)-1)
#define PAGE	4096UL
#define ROUND(n, to)	(((u64)(n) + (to) - 1) & ~((u64)(to) - 1))
#define NELEM(a)	(sizeof(a) / sizeof((a)[0]))

/* Read a field of a structure that Windows lays out. */
#define FIELD(type, base, off)	(*(type *)((uintptr_t)(base) + (off)))

/*
 * What a system DLL exports.  The DLLs share tables: programs look for the
 * same function in kernel32, kernelbase and api-ms-win-core-*.
 */
struct export {
	const char *name;	/* "#2" for an ordinal */
	const void *addr;
};
#define F(name)		{ #name, name }		/* kernel32's own names */
#define C(name)		{ #name, c_##name }	/* names libc has too */
#define END		{ NULL, NULL }

extern const struct export file_exports[], proc_exports[], con_exports[],
    sync_exports[], lock_exports[], thread_exports[], mem_exports[], nls_exports[], stdio_exports[],
    crt_exports[], math_exports[], advapi32_exports[], registry_exports[], user32_exports[],
    shell32_exports[], oleaut32_exports[], ntdll_exports[],
    ws2_32_exports[], ole32_exports[], comctl32_exports[];

/* pe.c: images and the list of modules */
struct object;
struct module {
	struct module *next;
	u8 *base;		/* the image; for a system DLL a mere mark */
	u32 size;
	const struct export *const *tables;	/* a system DLL, or NULL */
	char *path;		/* as Windows spells it */
	char name[64];		/* lower case, with the extension */
	u32 entry;
	int initialised;
	int refs;
	int tls;		/* its thread-local block's number, plus one */
	int no_thread_calls;	/* DisableThreadLibraryCalls() */
};
extern struct module *modules, *the_program;
struct module	*load_program(const char *);
struct module	*load_library(const char *);
struct module	*find_module(const char *);
struct module	*module_at(const void *);
void		*find_export(struct module *, const char *, u32);
void		 notify_modules(u32);
void		 notify_thread(u32);	/* of the one that calls */

/* main.c */
extern int trace;
extern u8 peb[];
extern u64 the_heap;
void	die(const char *, ...) __dead __printflike(1, 2);
void	unsupported(const char *, ...) __dead __printflike(1, 2);
void	leave(u32) __dead;

/* thread.c, lock.c */
#define MAX_TLS		64
struct thread {
	struct thread *next;
	u8 *block;		/* the TEB, 8 KB, the same address in GS */
	void *own_block;	/* the same to be freed */
	u32 id;
	struct object *object;
	HANDLE closes_itself;	/* _beginthread(): at the end */
	u8 *tls[MAX_TLS];	/* a block for each module that has one */
	void *fls[64];
	u32 com_depth, sta;
	struct queue *queue;	/* msg.c: its messages */
};
extern struct thread *threads, the_first;
extern __thread struct thread *me;
extern int running;
typedef W void (*fls_end)(void *);
extern fls_end fls_callback[];
#define teb	(me->block)
#define my_id	(me->id)
W void	ExitThread(u32);
void	first_thread(u8 *);
void	fill_block(struct thread *, u8 *, u64);
void	use_block(void);
void	make_tls(struct thread *);	/* pe.c */
void	free_tls(struct thread *);

/* The lock of all that winrun keeps for the program.  LOCKED: to the end of
 * the block it stands in. */
void	lock(void);
void	unlock(const int *);
#define LOCKED	int locked_ __attribute__((cleanup(unlock), unused)) = \
		    (lock(), 0)
W void	InitializeCriticalSection(u8 *);
W void	EnterCriticalSection(u8 *);
W void	LeaveCriticalSection(u8 *);
#define FOREVER	0xffffffff

/* k32_sync.c */
HANDLE	make_event(void);
void	ring_event(HANDLE, int);
W u32	WaitForMultipleObjects(u32, const HANDLE *, BOOL, u32);
void	wait_resumed(struct object *);
void	thread_ended(struct object *, u32, u32);

/* text.c: UTF-8 is the "ANSI" code page */
size_t	to16(const char *, size_t, wc *, size_t);
size_t	to8(const wc *, size_t, char *, size_t);
wc	*dup16(const char *);
char	*dup8(const wc *);
size_t	len16(const wc *);
int	cmpi16(const wc *, const wc *);
wc	upper16(wc);
wc	lower16(wc);
BOOL	match_spec(const wc *, const wc *);

/* path.c: C:\ is the root directory */
char	*unix_path(const char *);
char	*win_path(const char *);
char	*full_path(const char *);
char	*win_pathlist(const char *);
char	*unix_pathlist(const char *);
char	*search_program(const char *, const char *);
char	*search_file(const char *, const char *, int);
extern const struct export path_exports[];

/* error.c */
#define ERROR_FILE_NOT_FOUND	2
#define ERROR_ACCESS_DENIED	5
#define ERROR_INVALID_HANDLE	6
#define ERROR_NOT_ENOUGH_MEMORY	8
#define ERROR_NO_MORE_FILES	18
#define ERROR_NOT_SUPPORTED	50
#define ERROR_FILE_EXISTS	80
#define ERROR_INVALID_PARAMETER	87
#define ERROR_BROKEN_PIPE	109
#define ERROR_INSUFFICIENT_BUFFER 122
#define ERROR_INVALID_NAME	123
#define ERROR_MOD_NOT_FOUND	126
#define ERROR_PROC_NOT_FOUND	127
#define ERROR_ALREADY_EXISTS	183
#define ERROR_ENVVAR_NOT_FOUND	203
#define ERROR_INVALID_ADDRESS	487
#define last_error	FIELD(u32, teb, 0x68)
u32	win_error(int);
BOOL	fail(u32);		/* set the last error, return FALSE */
BOOL	fail_errno(void);
BOOL	fail_path(const char *);	/* the file, or the way there? */
int	crt_errno_of(int);
const char *error_text(u32);

/* handle.c */
enum kind { H_FILE = 1, H_FIND, H_PROCESS, H_EVENT, H_MUTEX, H_SEMAPHORE,
    H_MAPPING, H_THREAD };
struct object {
	enum kind kind;
	int refs;
	int fd;			/* H_FILE, H_MAPPING; -1 for none */
	int append, inherit;
	char *path;		/* H_FILE: to be deleted at close */
	char *name;		/* H_FILE: what CreateFile opened; or its name */
	pid_t pid;		/* H_PROCESS; H_THREAD: its number */
	int done;
	u32 status;
	int signalled, manual;	/* H_EVENT; H_SEMAPHORE and H_MUTEX count */
	int limit;		/* H_SEMAPHORE */
	u32 owner;		/* H_MUTEX */
	int abandoned;
	int suspended, started;	/* H_THREAD */
	struct note *notes;	/* who waits: k32_sync.c */
	u64 size;		/* H_MAPPING */
	int shared;		/* its memory is a memfd, not a file */
	void *find;		/* H_FIND */
	u32 console_mode;
};
#define THIS_THREAD	((HANDLE)(intptr_t)-2)
struct object *new_object(enum kind);
void	let_go(struct object *);
struct object *named_object(const char *);
void	each_object(void (*)(struct object *, void *), void *);
HANDLE	new_handle(struct object *);
struct object *object_of(HANDLE, enum kind);	/* kind 0: any */
int	fd_of(HANDLE);
HANDLE	handle_of_fd(int);
BOOL	close_handle(HANDLE);
int	close_fd(int);
void	forget_fd(int);
void	delete_on_exit(void);
char	*list_handles(void);
void	keep_handles(void);
void	take_handles(const char *);

/* k32_file.c */
#define ATTR_READONLY	1
#define ATTR_DIRECTORY	0x10
#define ATTR_ARCHIVE	0x20
struct stat;
struct timespec;
u32	attributes_of(const struct stat *);
u64	filetime_of(const struct timespec *);
void	flush_views(void);

/* k32_find.c: what FindFirstFile and _findfirst share */
struct finder;
struct finder *find_open(const char *);
const char *find_next(struct finder *, struct stat *);
void	find_close(struct finder *);

/* k32_proc.c */
extern char *command_line;	/* UTF-8 */
extern wc *command_line16;
void	set_command_line(int, char **);
char	**split_command_line(const char *, int *);
void	set_environment(char **);
char	*get_env(const char *);
int	set_env(const char *, const char *);
void	use_environment(char **);
extern char **win_env;		/* what the program sees, UTF-8 */
pid_t	spawn(const char *, const char *, char *const *, const int[3],
	    const char *, int);
BOOL	reap(struct object *, int);
W u32 GetFileAttributesW(const wc *);
W BOOL CreateProcessW(const wc *, wc *, void *, void *, BOOL, u32, void *,
    const wc *, u8 *, u8 *);
int	processors(void);

/* k32_con.c */
void	restore_console(void);
int	key_waits(void);

/* k32_mem.c */
void	*w_alloc(u64, int);
void	*w_realloc(void *, u64, int);
void	w_free(void *);
u64	w_size(const void *);

/* crt.c, stdio.c, printf.c */
extern __thread int crt_errno;
int	crt_fail(void);		/* set the CRT's errno, return -1 */
void	run_atexit(void);
void	flush_all(void);
typedef char *ms_va;		/* 8-byte slots, one after the other */
int	format(void (*)(void *, const char *, size_t), void *, const char *,
	    ms_va, int);
int	format_buffer(char *, size_t, const char *, ms_va, int);
int	scan(const char *, const char *, ms_va);

/* asm.S */
u64	call_on_stack(void *, void *, void *);
W int	w_setjmp(void *, void *);
W void	w_longjmp(void *, int);

#define TRACE(...)	do { if (trace) trace_call(__VA_ARGS__); } while (0)
void	trace_call(const char *, ...) __printflike(1, 2);

#endif
