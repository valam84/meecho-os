/*
 * PE images: putting them into memory and tying them together.  Everything a
 * file says about itself is checked before it is used: a broken file must
 * end in a message, not in this program writing where the file pointed.
 */
#include "gui.h"
#include <sys/mman.h>
#include <sys/stat.h>
#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define DLL_PROCESS_ATTACH	1
#define MAX_IMAGE		(1U << 30)

struct module *modules, *the_program;
static int tls_used;
static struct module *ready[256];	/* in the order they may be started */
static int n_ready;

extern const struct export atom_exports[], actctx_exports[];
static const struct export *const kernel_tables[] = { file_exports, path_exports, atom_exports, actctx_exports,
    proc_exports, con_exports, sync_exports, lock_exports, thread_exports,
    mem_exports, nls_exports, resource_exports,
    ntdll_exports, NULL };
static const struct export *const crt_tables[] = { stdio_exports, crt_exports,
    math_exports, thread_exports, ntdll_exports, NULL };
static const struct export *const advapi32_tables[] = { advapi32_exports, registry_exports, NULL };
static const struct export *const user32_tables[] = { window_exports,
    msg_exports, control_exports, font_exports, resource_exports,
    dialog_exports, menu_exports, scroll_exports, icon_exports,
    user32_exports, NULL };
static const struct export *const gdi32_tables[] = { gdi32_exports,
    font_exports, NULL };
static const struct export *const msimg32_tables[] = { msimg32_exports, NULL };
extern const struct export shlwapi_exports[];
static const struct export *const shell32_tables[] = { shell32_exports, shlwapi_exports, NULL };
static const struct export *const oleaut32_tables[] = { oleaut32_exports, NULL };
static const struct export *const ws2_32_tables[] = { ws2_32_exports, NULL };
static const struct export *const ole32_tables[] = { ole32_exports, NULL };
extern const struct export image_exports[], toolbar_exports[];
static const struct export *const comctl32_tables[] = { comctl32_exports, image_exports, toolbar_exports, NULL };
extern const struct export version_exports[];
extern const struct export comdlg_exports[];
static const struct export *const comdlg_tables[] = { comdlg_exports, NULL };
static const struct export *const version_tables[] = { version_exports, NULL };
extern const struct export theme_exports[];
static const struct export *const theme_tables[] = { theme_exports, NULL };
extern const struct export bcrypt_exports[], trust_exports[], dwm_exports[];
static const struct export *const bcrypt_tables[] = { bcrypt_exports, NULL };
static const struct export *const trust_tables[] = { trust_exports, NULL };
static const struct export *const dwm_tables[] = { dwm_exports, NULL };
extern const struct export imm_exports[];
static const struct export *const imm_tables[] = { imm_exports, NULL };
extern const struct export plus_exports[];
static const struct export *const plus_tables[] = { plus_exports, NULL };
extern const struct export dbg_exports[];
static const struct export *const dbg_tables[] = { dbg_exports, NULL };
static const struct export *const no_tables[] = { NULL };

/* A name that ends in '*' stands for all that begin so. */
static const struct {
	const char *name;
	const struct export *const *tables;
} system_dlls[] = {
	{ "kernel32.dll", kernel_tables },	{ "kernelbase.dll", kernel_tables },
	{ "ntdll.dll", kernel_tables },		{ "api-ms-win-core-*", kernel_tables },
	{ "msvcrt.dll", crt_tables },		{ "ucrtbase.dll", crt_tables },
	{ "api-ms-win-crt-*", crt_tables },	{ "vcruntime140.dll", crt_tables },
	{ "advapi32.dll", advapi32_tables },	{ "bcryptprimitives.dll", advapi32_tables },
	{ "msimg32.dll", msimg32_tables },
	{ "user32.dll", user32_tables },	{ "shell32.dll", shell32_tables },
	{ "shlwapi.dll", shell32_tables },	{ "userenv.dll", shell32_tables },
	{ "oleaut32.dll", oleaut32_tables },
	/* Known, and empty so far: a program may start and not call them. */
	{ "ws2_32.dll", ws2_32_tables },	{ "wsock32.dll", ws2_32_tables },
	{ "ole32.dll", ole32_tables },		{ "gdi32.dll", gdi32_tables },
	{ "bcrypt.dll", bcrypt_tables },		{ "crypt32.dll", no_tables },
	{ "version.dll", version_tables },		{ "psapi.dll", no_tables },
	{ "iphlpapi.dll", no_tables },		{ "winmm.dll", no_tables },
	{ "dbghelp.dll", dbg_tables },		{ "secur32.dll", no_tables },
	{ "comctl32.dll", comctl32_tables },		{ "comdlg32.dll", comdlg_tables },
	{ "mpr.dll", no_tables },		{ "netapi32.dll", no_tables },
	{ "setupapi.dll", no_tables },		{ "winspool.drv", no_tables },
	{ "imm32.dll", imm_tables },
	{ "uxtheme.dll", theme_tables },
	{ "dwmapi.dll", dwm_tables },
	{ "cryptui.dll", no_tables },
	{ "ncrypt.dll", no_tables },
	{ "credui.dll", no_tables },
	{ "wintrust.dll", trust_tables },
	{ "cabinet.dll", no_tables },
	{ "winsta.dll", no_tables },
	{ "gdiplus.dll", plus_tables },
	{ "sensapi.dll", no_tables },
	{ "wininet.dll", no_tables },
	{ "oleacc.dll", no_tables },
	{ "ktmw32.dll", no_tables },
	{ "rpcrt4.dll", no_tables },		{ "powrprof.dll", no_tables },
};

static W void
missing(const char *name)
{
	unsupported("%s is not implemented", name);
}

/* A function that names what is missing when, and only when, it is called. */
static void *
stub(const char *dll, const char *name)
{
	static const u8 code[] = {
		0x48, 0xb9, 0, 0, 0, 0, 0, 0, 0, 0,	/* movq $name, %rcx */
		0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0,	/* movq $missing, %rax */
		0x48, 0x83, 0xe4, 0xf0,			/* andq $-16, %rsp */
		0x48, 0x83, 0xec, 0x20,			/* subq $32, %rsp */
		0xff, 0xd0 };				/* call *%rax */
	static u8 *next, *end;
	void *f = missing;
	char *text;
	u8 *s;

	if (next == NULL || next + 32 > end) {
		next = mmap(NULL, PAGE, PROT_READ | PROT_WRITE | PROT_EXEC,
		    MAP_PRIVATE | MAP_ANON, -1, 0);
		if (next == MAP_FAILED)
			die("out of memory");
		end = next + PAGE;
	}
	if (asprintf(&text, "%s (%s)", name, dll) < 0)
		die("out of memory");
	s = next;
	next += 32;
	memcpy(s, code, sizeof(code));
	memcpy(s + 2, &text, 8);
	memcpy(s + 12, &f, 8);
	return s;
}

/* n bytes at rva of the image, or the end of the matter. */
static void *
at(struct module *m, u64 rva, u64 n)
{
	if (rva > m->size || n > m->size - rva)
		die("%s: damaged: %#llx is outside the image", m->path,
		    (unsigned long long)rva);
	return m->base + rva;
}

static char *
string_at(struct module *m, u64 rva)
{
	char *s = at(m, rva, 1);

	if (memchr(s, '\0', m->size - rva) == NULL)
		die("%s: damaged: a name without an end", m->path);
	return s;
}

static u8 *
optional_header(struct module *m)
{
	return m->base + FIELD(u32, m->base, 0x3c) + 24;
}

/* Entry i of the data directory; 0 if there is none. */
static u32
directory(struct module *m, u32 i, u32 *size)
{
	u8 *o = optional_header(m);

	if (i >= FIELD(u32, o, 108))
		return 0;
	*size = FIELD(u32, o, 112 + 8 * i + 4);
	return *size != 0 ? FIELD(u32, o, 112 + 8 * i) : 0;
}

static void
relocate(struct module *m, u64 delta)
{
	u32 size, rva = directory(m, 5, &size), done = 0;

	if (rva == 0)
		return;
	at(m, rva, size);
	while (size - done >= 8) {
		u32 page = FIELD(u32, m->base, rva + done);
		u32 len = FIELD(u32, m->base, rva + done + 4), i;

		if (len < 8 || len > size - done)
			break;
		for (i = 8; i + 2 <= len; i += 2) {
			u16 r = FIELD(u16, m->base, rva + done + i);
			u64 v;

			if (r >> 12 == 0)
				continue;
			if (r >> 12 != 10)
				die("%s: relocation of type %d", m->path,
				    r >> 12);
			memcpy(&v, at(m, (u64)page + (r & 0xfff), 8), 8);
			v += delta;
			memcpy(m->base + page + (r & 0xfff), &v, 8);
		}
		done += len;
	}
}

/*
 * Memory for an image of size bytes, at its own address if that is free.  A
 * file without relocations has to be there; this program itself is linked
 * high (Makefile) to leave the usual 0x400000 to it.
 */
static u8 *
image_memory(const char *path, u64 want, u32 size, int must)
{
	extern char __executable_start[];
	const int prot = PROT_READ | PROT_WRITE | PROT_EXEC;
	u8 *p = mmap((void *)want, size, prot, MAP_PRIVATE | MAP_ANON, -1, 0);

	if (p == MAP_FAILED)
		die("%s: no memory for an image of %u KB", path, size / 1024);
	if (!must || (u64)p == want)
		return p;
	munmap(p, size);
	if (want >= PAGE && want + size <= (u64)__executable_start) {
		p = mmap((void *)want, size, prot,
		    MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
		if (p != MAP_FAILED)
			return p;
	}
	die("%s: has to be at %#llx, where this system cannot put it yet",
	    path, (unsigned long long)want);
}

static void
read_at(const char *path, int fd, void *to, size_t n, off_t off)
{
	ssize_t r;

	for (; n > 0; n -= r, off += r, to = (u8 *)to + r)
		if ((r = pread(fd, to, n, off)) <= 0)
			die("%s: cannot be read", path);
}

static void bind_imports(struct module *);

static struct module *
add_module(const char *name)
{
	struct module *m = calloc(1, sizeof(*m)), **p;
	size_t i;

	if (m == NULL)
		die("out of memory");
	for (i = 0; name[i] && i < sizeof(m->name) - 1; i++)
		m->name[i] = tolower((u8)name[i]);
	for (p = &modules; *p != NULL; p = &(*p)->next)
		;
	*p = m;
	m->refs = 1;
	return m;
}

/* Load a file of this system's name path. */
static struct module *
load_image(const char *path)
{
	const char *slash = strrchr(path, '/');
	struct module *m;
	struct stat st;
	u8 head[PAGE];
	u32 pe, n_sections, opt_size, headers, i;
	u64 want, table;
	char *real;
	int fd;

	if ((fd = open(path, O_RDONLY)) < 0 || fstat(fd, &st) != 0)
		die("%s: cannot be opened", path);
	memset(head, 0, sizeof(head));
	read_at(path, fd, head, st.st_size < (off_t)PAGE ? st.st_size : PAGE, 0);
	pe = FIELD(u32, head, 0x3c);
	if (st.st_size < 0x40 || head[0] != 'M' || head[1] != 'Z')
		die("%s: not a Windows program", path);
	if (pe > PAGE - 24 - 240 || memcmp(head + pe, "PE\0\0", 4) != 0)
		die("%s: a DOS or 16-bit program", path);
	if (FIELD(u16, head, pe + 4) == 0x14c)
		die("%s: a 32-bit program; only 64-bit ones run here", path);
	if (FIELD(u16, head, pe + 4) != 0x8664 ||
	    FIELD(u16, head, pe + 24) != 0x20b)
		die("%s: a program for another processor", path);

	n_sections = FIELD(u16, head, pe + 6);
	opt_size = FIELD(u16, head, pe + 20);
	want = FIELD(u64, head, pe + 24 + 24);
	headers = FIELD(u32, head, pe + 24 + 60);
	table = (u64)pe + 24 + opt_size;

	m = add_module(slash != NULL ? slash + 1 : path);
	m->size = FIELD(u32, head, pe + 24 + 56);
	if (m->size == 0 || m->size > MAX_IMAGE || (want & (PAGE - 1)) != 0 ||
	    headers > m->size || (off_t)headers > st.st_size ||
	    opt_size < 112 || FIELD(u32, head, pe + 24 + 108) > 16 ||
	    opt_size < 112 + 8 * FIELD(u32, head, pe + 24 + 108) ||
	    table + 40 * n_sections > headers)
		die("%s: damaged headers", path);
	m->size = ROUND(m->size, PAGE);
	real = realpath(path, NULL);
	m->path = win_path(real != NULL ? real : path);
	free(real);
	m->base = image_memory(path, want, m->size,
	    FIELD(u16, head, pe + 22) & 1);
	m->entry = FIELD(u32, head, pe + 24 + 16);

	read_at(path, fd, m->base, headers, 0);
	for (i = 0; i < n_sections; i++) {
		u8 *s = m->base + table + 40 * i;
		u32 mem = FIELD(u32, s, 8), rva = FIELD(u32, s, 12);
		u32 len = FIELD(u32, s, 16), off = FIELD(u32, s, 20);

		if (mem != 0 && len > mem)
			len = mem;
		if (len == 0)
			continue;
		if (rva < headers)
			die("%s: damaged: a section over the headers", path);
		at(m, rva, len);
		read_at(path, fd, m->base + rva, len, off);
	}
	close(fd);
	if (trace)
		fprintf(stderr, "winrun: %s at %p, %u KB, wanted %#llx\n",
		    m->name, m->base, m->size / 1024, (unsigned long long)want);
	/* The headers in memory say where the image is, not where it hoped. */
	memcpy(optional_header(m) + 24, &m->base, 8);
	if ((u64)m->base != want)
		relocate(m, (u64)m->base - want);
	bind_imports(m);
	if (n_ready == NELEM(ready))
		die("too many DLLs");
	ready[n_ready++] = m;
	return m;
}

static const struct export *const *
system_tables(const char *name)
{
	size_t i, n;

	for (i = 0; i < NELEM(system_dlls); i++) {
		n = strlen(system_dlls[i].name);
		if (system_dlls[i].name[n - 1] == '*' ?
		    strncasecmp(name, system_dlls[i].name, n - 1) == 0 :
		    strcasecmp(name, system_dlls[i].name) == 0)
			return system_dlls[i].tables;
	}
	return NULL;
}

static const char *
leaf(const char *name)
{
	const char *p = name;

	for (; *name; name++)
		if (*name == '/' || *name == '\\')
			p = name + 1;
	return p;
}

static int
library_name(char *full, size_t size, const char *name)
{
	int n = snprintf(full, size, "%s%s", name,
	    strchr(leaf(name), '.') ? "" : ".dll");

	return n >= 0 && (size_t)n < size;
}

struct module *
find_module(const char *name)
{
	char full[64];
	struct module *m;

	if (!library_name(full, sizeof(full), leaf(name)))
		return NULL;
	for (m = modules; m != NULL; m = m->next)
		if (strcasecmp(m->name, full) == 0)
			return m;
	return NULL;
}

/* The DLL called name, loaded if it is not yet; NULL if there is none. */
struct module *
load_library(const char *name)
{
	const struct export *const *tables;
	struct module *m = find_module(name);
	const char *base;
	char full[256], *path;

	if (m != NULL) {
		m->refs++;
		return m;
	}
	if (!library_name(full, sizeof(full), name))
		return NULL;
	base = leaf(full);
	if ((tables = system_tables(base)) != NULL) {
		m = add_module(base);
		m->tables = tables;
		m->size = PAGE;
		if ((m->base = calloc(1, PAGE)) == NULL)
			die("out of memory");
		memcpy(m->base, "MZ", 2);
		if (asprintf(&m->path, "C:\\Windows\\System32\\%s", base) < 0)
			die("out of memory");
		return m;
	}
	if ((path = search_file(full, NULL, 1)) == NULL)
		return NULL;
	m = load_image(path);
	free(path);
	return m;
}

struct module *
module_at(const void *addr)
{
	struct module *m;

	for (m = modules; m != NULL; m = m->next)
		if ((const u8 *)addr >= m->base &&
		    (const u8 *)addr < m->base + m->size)
			return m;
	return NULL;
}

/* The address of an export by name, or by ordinal if name is NULL. */
void *
find_export(struct module *m, const char *name, u32 ordinal)
{
	u32 size, rva, n_funcs, n_names, i, f;
	char number[16], *forward, *dot;
	const struct export *e;
	struct module *other;
	u8 *d;

	if (m->tables != NULL) {
		if (name == NULL) {
			snprintf(number, sizeof(number), "#%u", ordinal);
			name = number;
		}
		for (i = 0; m->tables[i] != NULL; i++)
			for (e = m->tables[i]; e->name != NULL; e++)
				if (strcmp(e->name, name) == 0)
					return __UNCONST(e->addr);
		return NULL;
	}
	if ((rva = directory(m, 0, &size)) == 0)
		return NULL;
	d = at(m, rva, 40);
	n_funcs = FIELD(u32, d, 20);
	n_names = FIELD(u32, d, 24);
	at(m, FIELD(u32, d, 28), 4ULL * n_funcs);
	at(m, FIELD(u32, d, 32), 4ULL * n_names);
	at(m, FIELD(u32, d, 36), 2ULL * n_names);
	if (name != NULL) {
		for (i = 0; i < n_names; i++)
			if (strcmp(string_at(m, FIELD(u32, m->base,
			    FIELD(u32, d, 32) + 4 * i)), name) == 0)
				break;
		if (i == n_names)
			return NULL;
		i = FIELD(u16, m->base, FIELD(u32, d, 36) + 2 * i);
	} else
		i = ordinal - FIELD(u32, d, 16);
	if (i >= n_funcs ||
	    (f = FIELD(u32, m->base, FIELD(u32, d, 28) + 4 * i)) == 0)
		return NULL;
	if (f < rva || f >= rva + size)
		return at(m, f, 1);

	/* "OTHER.Function": the export lives elsewhere. */
	forward = strdup(string_at(m, f));
	if ((dot = strrchr(forward, '.')) == NULL)
		return NULL;
	*dot++ = '\0';
	other = load_library(forward);
	if (other == NULL)
		return NULL;
	return *dot == '#' ? find_export(other, NULL, atoi(dot + 1)) :
	    find_export(other, dot, 0);
}

static void
bind_imports(struct module *m)
{
	u32 size, rva = directory(m, 1, &size);

	if (rva == 0)
		return;
	for (;; rva += 20) {
		u8 *d = at(m, rva, 20);
		u32 names = FIELD(u32, d, 0), slots = FIELD(u32, d, 16);
		struct module *from;
		char *dll;

		if (FIELD(u32, d, 12) == 0 || slots == 0)
			break;
		dll = string_at(m, FIELD(u32, d, 12));
		if ((from = load_library(dll)) == NULL)
			die("%s needs %s, which is not here", m->name, dll);
		if (names == 0)
			names = slots;
		for (;; names += 8, slots += 8) {
			u64 what = FIELD(u64, at(m, names, 8), 0);
			char number[16];
			const char *name;
			void *f;

			if (what == 0)
				break;
			if (what >> 63) {
				snprintf(number, sizeof(number), "#%u",
				    (u32)(what & 0xffff));
				name = number;
				f = find_export(from, NULL, what & 0xffff);
			} else {
				name = string_at(m, (what & 0x7fffffff) + 2);
				f = find_export(from, name, 0);
			}
			if (f == NULL) {
				if (trace)
					fprintf(stderr, "winrun: no %s in %s\n",
					    name, dll);
				f = stub(dll, name);
			}
			memcpy(at(m, slots, 8), &f, 8);
		}
	}
}

typedef W void (*tls_callback)(void *, u32, void *);

/* The thread-local block of module m for one thread, as the file has it. */
static u8 *
tls_block(struct module *m)
{
	u32 size;
	u8 *d = at(m, directory(m, 9, &size), 40), *block;
	u64 first = FIELD(u64, d, 0), len = FIELD(u64, d, 8) - first;
	u64 zero = FIELD(u32, d, 32);

	if (posix_memalign((void **)&block, 64, len + zero + 64) != 0)
		die("out of memory");
	memcpy(block, (void *)first, len);
	memset(block + len, 0, zero + 64);
	return block;
}

/* A new thread gets the blocks of the modules that are here already. */
void
make_tls(struct thread *t)
{
	struct module *m;

	for (m = modules; m != NULL; m = m->next)
		if (m->tls != 0)
			t->tls[m->tls - 1] = tls_block(m);
}

void
free_tls(struct thread *t)
{
	int i;

	for (i = 0; i < tls_used; i++) {
		free(t->tls[i]);
		t->tls[i] = NULL;
	}
}

static void
call_tls(struct module *m, u32 reason)
{
	u32 size, rva = directory(m, 9, &size);
	tls_callback *call;

	if (rva != 0 && (call = FIELD(void *, m->base, rva + 24)) != NULL)
		for (; *call != NULL; call++)
			(*call)(m->base, reason, NULL);
}

/* Give a module its thread-local blocks, one in every thread there is. */
static void
start_tls(struct module *m)
{
	u32 size, rva = directory(m, 9, &size);
	struct thread *t;
	u64 first, last;
	u8 *d;

	if (rva == 0)
		return;
	d = at(m, rva, 40);
	first = FIELD(u64, d, 0);
	last = FIELD(u64, d, 8);
	if (last < first)
		die("%s: damaged thread-local block", m->path);
	if (last != first)
		at(m, first - (u64)m->base, last - first);
	if (tls_used == MAX_TLS)
		die("too many thread-local blocks");
	*(u32 *)at(m, FIELD(u64, d, 16) - (u64)m->base, 4) = tls_used;
	m->tls = ++tls_used;
	for (t = threads; t != NULL; t = t->next)
		t->tls[m->tls - 1] = tls_block(m);
}

typedef W int (*dll_main)(void *, u32, void *);

/* A thread begins (2) or ends (3): every DLL that wants to hears of it. */
void
notify_thread(u32 reason)
{
	int i;

	for (i = 0; i < n_ready; i++) {
		struct module *m = ready[reason == 2 ? i : n_ready - 1 - i];

		if (!m->initialised)
			continue;
		call_tls(m, reason);
		if (m != the_program && m->entry != 0 && !m->no_thread_calls)
			((dll_main)(m->base + m->entry))(m->base, reason, NULL);
	}
}

/*
 * Start what has been loaded and not started, each DLL after those it needs;
 * at the end tell them of it in the opposite order.  The program's own entry
 * point is not among them: main() calls it.
 */
void
notify_modules(u32 reason)
{
	int i;
	LOCKED;

	for (i = 0; i < n_ready; i++) {
		struct module *m = ready[reason == DLL_PROCESS_ATTACH ? i :
		    n_ready - 1 - i];

		if (m->initialised == (reason == DLL_PROCESS_ATTACH))
			continue;
		m->initialised = reason == DLL_PROCESS_ATTACH;
		if (reason == DLL_PROCESS_ATTACH)
			start_tls(m);
		call_tls(m, reason);
		if (m == the_program || m->entry == 0)
			continue;
		if (!((dll_main)(m->base + m->entry))(m->base, reason,
		    (void *)1) &&
		    reason == DLL_PROCESS_ATTACH)
			die("%s refused to start", m->name);
	}
}

struct module *
load_program(const char *path)
{
	/* The first in the list is the program, before any DLL it needs. */
	char *real = realpath(path, NULL);
	struct module self;

	/* search_program() looks beside the_program while it is loading. */
	memset(&self, 0, sizeof(self));
	self.path = win_path(real != NULL ? real : path);
	free(real);
	the_program = &self;
	load_image(path);
	the_program = modules;
	free(self.path);
	return the_program;
}
