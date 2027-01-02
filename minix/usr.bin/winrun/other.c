/* The little that console programs want of the remaining system DLLs. */
#include "gui.h"
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---- ntdll: exceptions have to wait for signals that carry an address ---- */

static W void *no_filter(void *f) { return NULL; }
static W void *add_handler(u32 first, void *f) { return f; }
static W u32 remove_handler(void *f) { return f != NULL; }
static W int pass_on(void *e) { return 0; }
static W u8 accepted(void *table, u32 n, u64 base) { return 1; }

static W void
RaiseException(u32 code, u32 flags, u32 n, const u64 *args)
{
	unsupported("exception %#x: exceptions are not handled yet", code);
}

static W void
no_throw(void *object, void *type)
{
	unsupported("a C++ exception: exceptions are not handled yet");
}

/* What unwind tables point at; nothing here walks them. */
static W int
no_handler(void)
{
	unsupported("an exception handler: exceptions are not handled yet");
}

static W void *
encoded(void *p)
{
	return p;
}

/* Unwind information of a DLL or the program, sorted by address. */
static W void *
RtlLookupFunctionEntry(u64 pc, u64 *base, void *history)
{
	struct module *m = module_at((void *)pc);

	if (m != NULL && base != NULL)
		*base = (u64)m->base;
	return NULL;
}
static W void *RtlPcToFileHeader(void *pc, void **base)
{ struct module *m = module_at(pc); return *base = m ? m->base : NULL; }
static W u32 RtlNtStatusToDosError(u32 s) { return s == 0 ? 0 : 317; }

/* ---- kernel32: the machine's name ---- */

static W BOOL
GetComputerNameA(char *buf, u32 *room)
{
	char name[64], *p;
	u32 n;

	if (gethostname(name, sizeof(name)) != 0 || *name == '\0')
		strcpy(name, "MEECHO");
	name[sizeof(name) - 1] = '\0';
	name[strcspn(name, ".")] = '\0';
	for (p = name; *p; p++)
		if (*p >= 'a' && *p <= 'z')
			*p -= 32;
	n = strlen(name);
	if (*room <= n) {
		*room = n + 1;
		return fail(111);		/* ERROR_BUFFER_OVERFLOW */
	}
	strcpy(buf, name);
	*room = n;
	return 1;
}

static W BOOL
GetComputerNameW(wc *buf, u32 *room)
{
	char name[64];
	u32 n = sizeof(name);

	GetComputerNameA(name, &n);
	if (*room <= n) {
		*room = n + 1;
		return fail(111);
	}
	to16(name, n + 1, buf, *room);
	*room = n;
	return 1;
}
static W BOOL GetComputerNameExW(int kind, wc *buf, u32 *room)
{ return GetComputerNameW(buf, room); }

static W BOOL nothing_known(void) { return fail(ERROR_NOT_SUPPORTED); }
static W BOOL accepted_call(void) { return 1; }
static W HANDLE no_volume(void) { return fail(ERROR_NOT_SUPPORTED), INVALID; }

extern W void RtlCaptureContext(void *);
const struct export ntdll_exports[] = {
	F(RtlCaptureContext),
	{ "SetUnhandledExceptionFilter", no_filter },
	{ "UnhandledExceptionFilter", pass_on },
	{ "RtlAddFunctionTable", accepted }, F(RaiseException),
	{ "_CxxThrowException", no_throw }, { "EncodePointer", encoded },
	{ "DecodePointer", encoded }, { "RtlEncodePointer", encoded },
	{ "RtlDecodePointer", encoded }, F(RtlLookupFunctionEntry),
	{ "AddVectoredExceptionHandler", add_handler },
	{ "RtlAddVectoredExceptionHandler", add_handler },
	{ "RemoveVectoredExceptionHandler", remove_handler },
	{ "__C_specific_handler", no_handler },
	{ "__CxxFrameHandler", no_handler }, { "__CxxFrameHandler3", no_handler },
	{ "?terminate@@YAXXZ", no_handler },
	{ "??1type_info@@UEAA@XZ", no_handler },
	F(GetComputerNameA), F(GetComputerNameW), F(GetComputerNameExW),
	{ "FindFirstVolumeW", no_volume },
	{ "QueryInformationJobObject", nothing_known },
	{ "SetThreadStackGuarantee", accepted_call },
	F(RtlPcToFileHeader), F(RtlNtStatusToDosError),
	END
};

/* ---- advapi32: no Windows access rights ---- */

static W BOOL GetUserNameW(wc *buf, u32 *room);

static W BOOL
GetUserNameA(char *buf, u32 *room)
{
	struct passwd *pw = getpwuid(getuid());
	const char *name = pw != NULL ? pw->pw_name : "user";
	u32 n = strlen(name) + 1;

	if (*room < n) {
		*room = n;
		return fail(ERROR_INSUFFICIENT_BUFFER);
	}
	memcpy(buf, name, n);
	*room = n;
	return 1;
}

static W BOOL
GetUserNameW(wc *buf, u32 *room)
{
	char name[64];
	u32 n = sizeof(name);

	if (!GetUserNameA(name, &n))
		return 0;
	if (*room < n) {
		*room = n;
		return fail(ERROR_INSUFFICIENT_BUFFER);
	}
	*room = to16(name, n, buf, *room);
	return 1;
}

static W BOOL yes(void) { return 1; }
static W BOOL not_supported(void) { return fail(ERROR_NOT_SUPPORTED); }
static W BOOL
CheckTokenMembership(HANDLE token, void *sid, BOOL *member)
{
	*member = geteuid() == 0;	/* it is always the administrators */
	return 1;
}
static W u8 random_bytes(void *buf, u32 n) { arc4random_buf(buf, n); return 1; }
static W BOOL ProcessPrng(void *buf, u64 n) { arc4random_buf(buf, n); return 1; }

static W BOOL
AllocateAndInitializeSid(const u8 *authority, u8 count, u32 a, u32 b,
    u32 c, u32 d, u32 e, u32 f, u32 g, u32 h, u8 **out)
{
	u32 sub[] = { a, b, c, d, e, f, g, h };
	u8 *p;

	if (!authority || !out || count > 8)
		return fail(ERROR_INVALID_PARAMETER);
	if (!(p = malloc(8 + count * 4)))
		return fail(ERROR_NOT_ENOUGH_MEMORY);
	p[0] = 1;
	p[1] = count;
	memcpy(p + 2, authority, 6);
	memcpy(p + 8, sub, count * 4);
	*out = p;
	return 1;
}
static W void *FreeSid(void *sid) { free(sid); return NULL; }

/* No Windows policy store or account privileges. LSA uses NTSTATUS. */
static W u32
LsaOpenPolicy(void *system, void *attrs, u32 access, HANDLE *out)
{
	if (out)
		*out = NULL;
	return 0xc0000022;
}
static W u32 LsaClose(HANDLE h) { return 0xc0000008; }
static W u32 LsaAddAccountRights(HANDLE h, void *sid, void *rights, u32 count)
{ return 0xc0000008; }
static W BOOL
LookupAccountNameW(const wc *sys, const wc *name, void *sid, u32 *n, wc *domain,
    u32 *room, u32 *use)
{ return fail(1332); }	/* ERROR_NONE_MAPPED */

const struct export advapi32_exports[] = {
	F(LsaOpenPolicy), F(LsaClose), F(LsaAddAccountRights), F(LookupAccountNameW),
	F(AllocateAndInitializeSid), F(FreeSid),
	F(GetUserNameA), F(GetUserNameW), { "OpenProcessToken", not_supported },
	{ "AdjustTokenPrivileges", not_supported },
	{ "LookupPrivilegeValueA", not_supported },
	{ "LookupPrivilegeValueW", not_supported },
	{ "GetTokenInformation", not_supported }, F(CheckTokenMembership),
	{ "GetFileSecurityW", not_supported },
	{ "SetFileSecurityW", not_supported },
	{ "InitializeSecurityDescriptor", yes },
	{ "SetSecurityDescriptorDacl", yes },
	{ "SystemFunction036", random_bytes },
	F(ProcessPrng),
	END
};

/* ---- user32 ---- */

static W int
wsprintfA(char *buf, const char *f, ...)
{
	__builtin_ms_va_list ap;
	int n;

	__builtin_ms_va_start(ap, f);
	n = format_buffer(buf, 1024, f, ap, 0);
	__builtin_ms_va_end(ap);
	return n;
}

/* A single character in the pointer's place is converted by itself. */
static W wc *
CharUpperW(wc *s)
{
	wc *p;

	if ((u64)s < 0x10000)
		return (wc *)(u64)upper16((u64)s);
	for (p = s; *p; p++)
		*p = upper16(*p);
	return s;
}

static W wc *
CharLowerW(wc *s)
{
	wc *p;

	if ((u64)s < 0x10000)
		return (wc *)(u64)lower16((u64)s);
	for (p = s; *p; p++)
		*p = lower16(*p);
	return s;
}

static W char *
CharNextA(const char *s)
{
	if (*s)
		while ((*++s & 0xc0) == 0x80)
			;
	return __UNCONST(s);
}

static W char *
CharPrevExA(u16 cp, const char *start, const char *s, u32 flags)
{
	if (s > start)
		while (--s > start && (*s & 0xc0) == 0x80)
			;
	return __UNCONST(s);
}
static W char *CharPrevA(const char *start, const char *s)
{ return CharPrevExA(0, start, s, 0); }
static W BOOL same_text(const char *from, char *to)
{ strcpy(to, from); return 1; }


static W int
wsprintfW(wc *buf, const wc *fmt, ...)
{
	__builtin_ms_va_list ap;
	char *f = dup8(fmt), text[4096];
	size_t n;

	__builtin_ms_va_start(ap, fmt);
	format_buffer(text, sizeof(text), f, ap, 1);
	__builtin_ms_va_end(ap);
	free(f);
	n = to16(text, strlen(text), buf, 1023);
	if (n > 1023)
		n = 1023;
	buf[n] = 0;
	return n;
}

static W BOOL
MessageBeep(u32 type)
{
	return (isatty(2) && write(2, "\a", 1) == 1) || fail(ERROR_NOT_SUPPORTED);
}

const struct export user32_exports[] = {
	F(wsprintfW), F(MessageBeep),
	F(wsprintfA), F(CharUpperW), F(CharLowerW), F(CharNextA), F(CharPrevA),
	F(CharPrevExA), { "CharToOemA", same_text }, { "OemToCharA", same_text },
	END
};

/* ---- shell32, shlwapi, userenv ---- */

static W wc **
CommandLineToArgvW(const wc *line, int *count)
{
	char *n = dup8(line), **v = split_command_line(n, count);
	size_t room = (*count + 1) * sizeof(wc *), k = 0;
	wc **out, *d;
	int i;

	for (i = 0; i < *count; i++)
		k += to16(v[i], strlen(v[i]) + 1, NULL, 0);
	if ((out = w_alloc(room + k * 2, 0)) == NULL)
		die("out of memory");
	d = (wc *)(out + *count + 1);
	for (i = 0; i < *count; i++) {
		out[i] = d;
		d += to16(v[i], strlen(v[i]) + 1, d, k);
	}
	out[i] = NULL;
	free(v[0]);
	free(v);
	free(n);
	return out;
}

static W BOOL
PathIsRelativeA(const char *p)
{
	return !(p[0] == '\\' || p[0] == '/' || (p[0] != '\0' && p[1] == ':'));
}

static W BOOL
PathIsRelativeW(const wc *p)
{
	return !(p[0] == '\\' || p[0] == '/' || (p[0] != 0 && p[1] == ':'));
}

static W BOOL
GetUserProfileDirectoryW(HANDLE token, wc *buf, u32 *room)
{
	const char *p = get_env("USERPROFILE");
	u32 n;

	if (p == NULL)
		return fail(ERROR_FILE_NOT_FOUND);
	n = to16(p, strlen(p) + 1, buf, *room);
	if (n > *room) {
		*room = n;
		return fail(ERROR_INSUFFICIENT_BUFFER);
	}
	*room = n;
	return 1;
}

/* SHGetFolderPath: the few folders a console program asks for. */
static const char *
folder(int which)
{
	const char *home = get_env("USERPROFILE");
	static __thread char buf[1024];

	switch (which & 0xff) {
	case 0: case 0x10: case 0x05: case 0x28:			/* documents, the profile */
		return home;
	case 0x1a: case 0x1c:			/* application data */
		snprintf(buf, sizeof(buf), "%s\\.config",
		    home != NULL ? home : "C:");
		return buf;
	case 0x11: return "C:\\";
	case 0x24: return "C:\\Windows";
	case 0x25: return "C:\\Windows\\System32";
	default: return NULL;
	}
}

static W u32
SHGetFolderPathW(HANDLE w, int which, HANDLE token, u32 flags, wc *buf)
{
	const char *p = folder(which);

	if (p == NULL)
		return 0x80070002;
	to16(p, strlen(p) + 1, buf, 260);
	return 0;
}

static W u32
SHGetFolderPathA(HANDLE w, int which, HANDLE token, u32 flags, char *buf)
{
	const char *p = folder(which);

	if (p == NULL)
		return 0x80070002;
	strlcpy(buf, p, 260);
	return 0;
}

static W void
DragAcceptFiles(HANDLE h, BOOL accept)
{
	struct window *w;
	LOCKED;

	if ((w = window_of(h)))
		w->exstyle = (w->exstyle & ~0x10u) | (accept ? 0x10 : 0);
}

/* One ITEMID with a UTF-16 file-system path and a final zero cb. */
static W u32
SHGetSpecialFolderLocation(HANDLE h, int which, u16 **out)
{
	const char *path = folder(which);
	size_t n;
	u16 *p;

	if (!out)
		return 0x80070057;
	*out = NULL;
	if (!path)
		return 0x80070002;
	n = to16(path, strlen(path) + 1, NULL, 0);
	if (n > 260)
		return 0x800700ce;
	if (!(p = w_alloc(2 * (n + 2), 0)))
		return 0x8007000e;
	p[0] = 2 * (n + 1);
	to16(path, strlen(path) + 1, p + 1, n);
	p[n + 1] = 0;
	*out = p;
	return 0;
}

static W BOOL
SHGetPathFromIDListW(const u16 *pidl, wc *out)
{
	u16 cb;

	if (!pidl || !out || (cb = *pidl) < 4 || cb > 522 || (cb & 1) ||
	    pidl[cb / 2 - 1] || pidl[cb / 2])
		return 0;
	memcpy(out, pidl + 1, cb - 2);
	return 1;
}

static W u32
DragQueryFileW(HANDLE drop, u32 index, wc *out, u32 room)
{
	const u8 *data = drop;
	const void *s;
	int wide;
	u32 i;
	wc *str;
	size_t n;

	if (!drop)
		return 0;
	wide = FIELD(u32, data, 16);
	s = data + FIELD(u32, data, 0);
	for (i = 0; (n = wide ? len16(s) : strlen(s)) != 0; i++) {
		if (i == index) {
			str = wide ? __UNCONST(s) : dup16(s);
			n = len16(str);
			if (out && room) {
				n = MIN(n, room - 1);
				memcpy(out, str, 2 * n);
				out[n] = 0;
			}
			if (!wide)
				free(str);
			return n;
		}
		s = (const u8 *)s + (n + 1) * (wide ? 2 : 1);
	}
	return index == ~0u ? i : 0;
}

static W void DragFinish(HANDLE drop) { w_free(drop); }

static W HANDLE
ShellExecuteW(HANDLE h, const wc *verb, const wc *file, const wc *args,
    const wc *dir, int show)
{
	u8 si[104] = { 104 }, pi[24] = { 0 };
	char *app, *params, *line;
	wc *cmd;
	BOOL ok;

	if (!file || (verb && *verb && cmpi16(verb, u"open")))
		return (HANDLE)31;
	app = dup8(file);
	params = dup8(args);
	if (asprintf(&line, "\"%s\"%s%s", app, params ? " " : "", params ? params : "") < 0)
		die("out of memory");
	cmd = dup16(line);
	free(app);
	free(params);
	free(line);
	ok = CreateProcessW(file, cmd, NULL, NULL, 0, 0, NULL, dir, si, pi);
	free(cmd);
	if (!ok)
		return (HANDLE)(u64)(last_error <= 32 ? last_error : 31);
	close_handle(FIELD(HANDLE, pi, 0));
	close_handle(FIELD(HANDLE, pi, 8));
	return (HANDLE)33;
}

static W u64
SHGetFileInfoW(const wc *file, u32 attrs, u8 *out, u32 size, u32 flags)
{
	static HANDLE lists[2];
	wc path[260];
	const wc *base, *s;
	HANDLE icon, list;
	int small = flags & 1;
	int side = small ? 16 : 32;
	size_t n;

	if (!file || !out || size < 696 || (flags & 0x2000))
		return 0;
	if (flags & 8) {
		if (!SHGetPathFromIDListW(file, path))
			return 0;
		file = path;
	}
	if (!(flags & 16) && (attrs = GetFileAttributesW(file)) == ~0u)
		return 0;
	base = file;
	for (s = file; *s; s++)
		if ((*s == '\\' || *s == '/') && s[1])
			base = s + 1;
	if (flags & 0x200) {
		n = MIN(len16(base), 259);
		memcpy(out + 16, base, n * 2);
		FIELD(wc, out, 16 + n * 2) = 0;
	}
	if (flags & 0x400) {
		const wc *type = attrs & 16 ? u"File folder" : u"File";
		memcpy(out + 536, type, (len16(type) + 1) * 2);
	}
	if (flags & 0x800)
		FIELD(u32, out, 12) = 0x40000000 | (attrs & 16 ? 0x20000000 : 0);
	if (!(flags & 0x4100))
		return 1;
	icon = load_icon(NULL, (wc *)32512, side, side, 0x8000);
	if (!icon)
		return 0;
	FIELD(int, out, 8) = 0;
	if (flags & 0x100)
		FIELD(HANDLE, out, 0) = CopyIcon(icon);
	if (!(flags & 0x4000))
		return 1;
	{
		LOCKED;
		list = lists[small];
		if (!list) {
			list = ImageList_Create(side, side, 0x21, 1, 1);
			if (ImageList_ReplaceIcon(list, -1, icon) < 0)
				return 0;
			lists[small] = list;
		}
	}
	return (u64)list;
}

/* The explicit application ID is process metadata. No external taskbar
 * service consumes it here. */
static wc app_id[129];
static W u32
SetCurrentProcessExplicitAppUserModelID(const wc *id)
{
	LOCKED;

	if (!id || !*id || len16(id) > 128)
		return 0x80070057;
	memcpy(app_id, id, (len16(id) + 1) * 2);
	return 0;
}
static W u32
GetCurrentProcessExplicitAppUserModelID(wc **out)
{
	size_t n;
	LOCKED;

	if (!out)
		return 0x80070057;
	*out = NULL;
	if (!*app_id)
		return 0x80070490;
	n = (len16(app_id) + 1) * 2;
	if (!(*out = w_alloc(n, 0)))
		return 0x8007000e;
	memcpy(*out, app_id, n);
	return 0;
}

const struct export shell32_exports[] = {
	F(SetCurrentProcessExplicitAppUserModelID),
	F(GetCurrentProcessExplicitAppUserModelID),
	F(SHGetSpecialFolderLocation), F(SHGetPathFromIDListW), F(SHGetFileInfoW),
	F(DragQueryFileW), F(DragFinish), F(ShellExecuteW),
	F(DragAcceptFiles),
	F(CommandLineToArgvW), F(PathIsRelativeA), F(PathIsRelativeW),
	F(GetUserProfileDirectoryW), F(SHGetFolderPathW), F(SHGetFolderPathA),
	END
};

/* ---- oleaut32: BSTR, a string with its length in front ---- */

static W wc *
SysAllocStringByteLen(const char *s, u32 n)
{
	u8 *p = w_alloc((u64)n + 10, 1);

	if (p == NULL)
		return NULL;
	FIELD(u32, p, 4) = n;
	if (s != NULL)
		memcpy(p + 8, s, n);
	return (wc *)(p + 8);
}
static W wc *SysAllocStringLen(const wc *s, u32 n)
{ return SysAllocStringByteLen((const char *)s, n * 2); }
static W wc *SysAllocString(const wc *s)
{ return s != NULL ? SysAllocStringLen(s, len16(s)) : NULL; }
static W void SysFreeString(wc *s) { if (s != NULL) w_free((u8 *)s - 8); }
static W u32 SysStringByteLen(const wc *s)
{ return s != NULL ? FIELD(u32, (const u8 *)s - 4, 0) : 0; }
static W u32 SysStringLen(const wc *s) { return SysStringByteLen(s) / 2; }

/* VARIANT, 24 bytes: a type and, at 8, the value.  Strings and numbers. */
static W u32
VariantClear(u8 *v)
{
	u16 type = FIELD(u16, v, 0);

	if (type == 8)
		SysFreeString(FIELD(wc *, v, 8));
	else if (type >= 0x2000 || type == 9 || type == 13)
		unsupported("a VARIANT of type %#x", type);
	FIELD(u16, v, 0) = 0;
	return 0;
}

static W u32
VariantCopy(u8 *to, const u8 *from)
{
	u16 type = FIELD(u16, from, 0);

	if (to == from)
		return 0;
	VariantClear(to);
	if (type >= 0x2000 || type == 9 || type == 13)
		unsupported("a VARIANT of type %#x", type);
	memcpy(to, from, 24);
	if (type == 8) {
		const wc *s = FIELD(wc *, from, 8);

		FIELD(wc *, to, 8) = s == NULL ? NULL :
		    SysAllocStringByteLen((const char *)s, SysStringByteLen(s));
	}
	return 0;
}

/* No registered OLE type libraries or MSFT/SLTG reader. */
static W u32
LoadTypeLib(const wc *path, void **out)
{
	if (!path || !out)
		return 0x80070057;
	*out = NULL;
	return 0x80029c4a;	/* TYPE_E_CANTLOADLIBRARY */
}

const struct export oleaut32_exports[] = {
	F(LoadTypeLib), { "#161", LoadTypeLib },
	F(SysAllocString), { "#2", SysAllocString },
	F(SysAllocStringLen), { "#4", SysAllocStringLen },
	F(SysFreeString), { "#6", SysFreeString },
	F(SysStringLen), { "#7", SysStringLen },
	F(VariantClear), { "#9", VariantClear },
	F(VariantCopy), { "#10", VariantCopy },
	F(SysStringByteLen), { "#149", SysStringByteLen },
	F(SysAllocStringByteLen), { "#150", SysAllocStringByteLen },
	END
};

/* ---- ws2_32: the start succeeds, sockets are still to come ---- */

static W int
WSAStartup(u16 version, u8 *out)
{
	memset(out, 0, 408);
	FIELD(u16, out, 0) = version;
	FIELD(u16, out, 2) = 0x202;
	return 0;
}
static W int WSACleanup(void) { return 0; }
static W u32 WSAGetLastError(void) { return last_error; }
static W void WSASetLastError(u32 e) { last_error = e; }

static W int
host_name(char *buf, int room)
{
	return gethostname(buf, room) == 0 ? 0 : -1;
}

const struct export ws2_32_exports[] = {
	F(WSAStartup), { "#115", WSAStartup }, F(WSACleanup),
	{ "#116", WSACleanup }, F(WSAGetLastError), { "#111", WSAGetLastError },
	F(WSASetLastError), { "#112", WSASetLastError },
	{ "gethostname", host_name }, { "#57", host_name },
	END
};

/* COM apartments belong to the calling thread. Flags other than the
 * threading model do not change the model of an existing apartment. */
static W u32
CoInitializeEx(void *reserved, u32 flags)
{
	if (reserved || (flags & ~14u))
		return 0x80070057;	/* E_INVALIDARG */
	if (me->com_depth && me->sta != (flags & 2))
		return 0x80010106;	/* RPC_E_CHANGED_MODE */
	me->sta = flags & 2;
	return me->com_depth++ != 0;	/* S_OK, then S_FALSE */
}

static W u32 CoInitialize(void *p) { return CoInitializeEx(p, 2); }

typedef W u32 (*ref_method)(void *);
static __thread void *message_filter;

static W u32
CoRegisterMessageFilter(void *object, void **previous)
{
	void *old;

	if (!me->com_depth)
		return 0x800401f0;	/* CO_E_NOTINITIALIZED */
	if (!me->sta)
		return 1;		/* S_FALSE, unavailable in the MTA */
	if (object)
		(*(ref_method **)object)[1](object);
	old = message_filter;
	message_filter = object;
	if (previous)
		*previous = old;
	else if (old)
		(*(ref_method **)old)[2](old);
	return 0;
}

static W void
CoUninitialize(void)
{
	if (me->com_depth && !--me->com_depth && message_filter) {
		void *old = message_filter;
		message_filter = NULL;
		(*(ref_method **)old)[2](old);
	}
}

static W void *CoTaskMemAlloc(u64 size) { return w_alloc(size, 0); }
static W void CoTaskMemFree(void *p) { w_free(p); }

/* IDropTarget starts with the three IUnknown methods. Keep one
 * reference for each registration. No cross-process transfers yet. */
struct target {
	struct target *next;
	HANDLE h;
	void *object;
};
static struct target *targets;

static W u32
RegisterDragDrop(HANDLE h, void *object)
{
	struct target *t;
	struct window *w = window_of(h);

	if (!w || w->q != my_queue())
		return 0x80040102;	/* DRAGDROP_E_INVALIDHWND */
	if (!object)
		return 0x80070057;
	if (!me->com_depth || !me->sta)
		return 0x8007000e;
	{
		LOCKED;
		for (t = targets; t; t = t->next)
			if (t->h == h)
				return 0x80040101;
		if (!(t = malloc(sizeof(*t))))
			return 0x8007000e;
		*t = (struct target){ targets, h, object };
		targets = t;
	}
	(*(ref_method **)object)[1](object);
	return 0;
}

W u32
RevokeDragDrop(HANDLE h)
{
	struct target **p, *t;
	void *object;

	{
		LOCKED;
		for (p = &targets; (t = *p) && t->h != h; p = &t->next)
			;
		if (!t)
			return 0x80040100;
		*p = t->next;
		object = t->object;
		free(t);
	}
	(*(ref_method **)object)[2](object);
	return 0;
}

/* There is no COM class server registered in winrun. */
static W u32
CoCreateInstance(const void *cls, HANDLE outer, u32 flags, const void *iid, void **out)
{
	if (!out)
		return 0x80004003;
	*out = NULL;
	return 0x80040154;	/* REGDB_E_CLASSNOTREG */
}

/* Only DLLs loaded by COM are eligible. CoCreateInstance cannot find
 * a registered class here. In particular, never drop a LoadLibrary ref. */
static W void
CoFreeUnusedLibraries(void)
{
	TRACE("CoFreeUnusedLibraries: no COM servers loaded");
}

const struct export ole32_exports[] = {
	F(CoCreateInstance), F(CoRegisterMessageFilter), F(CoFreeUnusedLibraries),
	F(RegisterDragDrop), F(RevokeDragDrop),
	{ "OleInitialize", CoInitialize }, { "OleUninitialize", CoUninitialize },
	F(CoTaskMemAlloc), F(CoTaskMemFree),
	F(CoInitialize), F(CoInitializeEx), F(CoUninitialize), END
};

/* The desktop has no Windows theme manager. */
static W HANDLE OpenThemeData(HANDLE w, const wc *cls)
{ return fail(ERROR_NOT_SUPPORTED), NULL; }
static W BOOL IsThemeActive(void) { return 0; }
static W BOOL IsAppThemed(void) { return 0; }
static W u32 CloseThemeData(HANDLE h) { return 0x80070006; }
static W u32 SetWindowTheme(HANDLE w, const wc *sub, const wc *id)
{ return 0x80070490; }	/* HRESULT_FROM_WIN32(ERROR_NOT_FOUND) */
static W u32 EnableThemeDialogTexture(HANDLE w, u32 flags)
{ return 0x80070490; }
static W u32 BufferedPaintStopAllAnimations(HANDLE w)
{ return 0x80004005; }	/* E_FAIL, buffered painting unavailable */
const struct export theme_exports[] = {
	F(BufferedPaintStopAllAnimations),
	F(EnableThemeDialogTexture), { "GetThemeFont", CloseThemeData },
	{ "GetThemeBackgroundContentRect", CloseThemeData },
	{ "DrawThemeTextEx", CloseThemeData }, { "GetThemeMargins", CloseThemeData },
	{ "GetThemeInt", CloseThemeData },
	F(OpenThemeData), F(IsThemeActive), F(IsAppThemed), F(CloseThemeData),
	F(SetWindowTheme), { "DrawThemeBackground", CloseThemeData },
	{ "DrawThemeText", CloseThemeData }, { "GetThemeColor", CloseThemeData },
	{ "GetThemePartSize", CloseThemeData }, END
};

/* No Authenticode provider or certificate store. No claim about the
 * signature (or even its presence) can be made. */
static W u32
WinVerifyTrust(HANDLE owner, const void *action, void *data)
{
	TRACE("WinVerifyTrust: no trust provider");
	return 0x800b0001;	/* TRUST_E_PROVIDER_UNKNOWN */
}
const struct export trust_exports[] = { F(WinVerifyTrust), END };

static W u32
DwmSetWindowAttribute(HANDLE h, u32 attribute, const void *data, u32 size)
{
	return window_of(h) ? 0x80263001 : 0x80070006; /* DWM_E_COMPOSITIONDISABLED */
}
static W u32
DwmGetColorizationColor(u32 *color, BOOL *opaque)
{
	return 0x80263001;
}
const struct export dwm_exports[] = {
	F(DwmSetWindowAttribute), F(DwmGetColorizationColor), END
};

/* The desktop has no IME or associated input contexts. */
static W HANDLE
ImmGetContext(HANDLE h)
{
	if (!window_of(h))
		fail(1400);
	return NULL;
}
const struct export imm_exports[] = { F(ImmGetContext), END };
