/* The little that console programs want of the remaining system DLLs. */
#include "winrun.h"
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

const struct export ntdll_exports[] = {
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

/* ---- advapi32: no registry yet, no Windows access rights ---- */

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
static W u32 no_key(void) { return ERROR_FILE_NOT_FOUND; }
static W u32 success(void) { return 0; }
static W u8 random_bytes(void *buf, u32 n) { arc4random_buf(buf, n); return 1; }
static W BOOL ProcessPrng(void *buf, u64 n) { arc4random_buf(buf, n); return 1; }

const struct export advapi32_exports[] = {
	F(GetUserNameA), F(GetUserNameW), { "OpenProcessToken", not_supported },
	{ "AdjustTokenPrivileges", not_supported },
	{ "LookupPrivilegeValueA", not_supported },
	{ "LookupPrivilegeValueW", not_supported },
	{ "GetTokenInformation", not_supported }, F(CheckTokenMembership),
	{ "GetFileSecurityW", not_supported },
	{ "SetFileSecurityW", not_supported },
	{ "InitializeSecurityDescriptor", yes },
	{ "SetSecurityDescriptorDacl", yes },
	{ "RegOpenKeyExA", no_key }, { "RegOpenKeyExW", no_key },
	{ "RegQueryValueExA", no_key }, { "RegQueryValueExW", no_key },
	{ "RegCloseKey", success }, { "SystemFunction036", random_bytes },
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


const struct export user32_exports[] = {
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
	case 0x05: case 0x28:			/* documents, the profile */
		return home;
	case 0x1a: case 0x1c:			/* application data */
		snprintf(buf, sizeof(buf), "%s\\.config",
		    home != NULL ? home : "C:");
		return buf;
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

const struct export shell32_exports[] = {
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

const struct export oleaut32_exports[] = {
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

static W void
CoUninitialize(void)
{
	if (me->com_depth)
		me->com_depth--;
}

const struct export ole32_exports[] = {
	F(CoInitialize), F(CoInitializeEx), F(CoUninitialize), END
};
