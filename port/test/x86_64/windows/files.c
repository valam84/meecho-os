/* kernel32: files, memory, time, consoles and the like. */
#include <windows.h>
#include <stdio.h>

static int bad, seen;
#define CHECK(x) do { seen++; if (!(x)) { bad++;			\
	printf("line %d: %s; error %lu\n", __LINE__, #x, GetLastError()); } } while (0)

static void
files(void)
{
	HANDLE h, h2, m;
	DWORD n, high;
	char b[MAX_PATH], b2[MAX_PATH], *p;
	WIN32_FIND_DATAA fd;
	BY_HANDLE_FILE_INFORMATION bi;
	LARGE_INTEGER li;
	FILETIME ft, ft2;
	SYSTEMTIME st;
	int i;

	CHECK(CreateDirectoryA("Dir", NULL));
	CHECK(!CreateDirectoryA("Dir", NULL) &&
	    GetLastError() == ERROR_ALREADY_EXISTS);
	h = CreateFileA("Dir\\File.txt", GENERIC_READ | GENERIC_WRITE, 0, NULL,
	    CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
	CHECK(h != INVALID_HANDLE_VALUE);
	CHECK(GetFinalPathNameByHandleA(h, b, sizeof(b), 0) > 12 &&
	    !memcmp(b, "\\\\?\\", 4) &&
	    !strcmp(b + strlen(b) - 13, "\\Dir\\File.txt"));
	CHECK(WriteFile(h, "0123456789", 10, &n, NULL) && n == 10);
	CHECK(SetFilePointer(h, 3, NULL, FILE_BEGIN) == 3);
	CHECK(ReadFile(h, b, 4, &n, NULL) && n == 4 && !memcmp(b, "3456", 4));
	li.QuadPart = -1;
	CHECK(SetFilePointerEx(h, li, &li, FILE_END) && li.QuadPart == 9);
	CHECK(SetEndOfFile(h) && GetFileSize(h, &high) == 9 && high == 0);
	CHECK(ReadFile(h, b, 4, &n, NULL) && n == 0);
	CHECK(GetFileInformationByHandle(h, &bi) && bi.nFileSizeLow == 9 &&
	    !(bi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY));

	m = CreateFileMappingA(h, NULL, PAGE_READWRITE, 0, 0, NULL);
	CHECK(m != NULL);
	p = MapViewOfFile(m, FILE_MAP_WRITE, 0, 0, 0);
	CHECK(p != NULL && !memcmp(p, "012345678", 9));
	p[0] = 'A';
	CHECK(UnmapViewOfFile(p));
	CHECK(CloseHandle(m));
	CHECK(SetFilePointer(h, 0, NULL, FILE_BEGIN) == 0 &&
	    ReadFile(h, b, 1, &n, NULL) && b[0] == 'A');
	CHECK(CloseHandle(h));
	CHECK(!CloseHandle(h) && GetLastError() == ERROR_INVALID_HANDLE);

	/* The case of a name does not matter. */
	CHECK(GetFileAttributesA("DIR/FILE.TXT") != INVALID_FILE_ATTRIBUTES);
	CHECK(GetFileAttributesA("dir") == FILE_ATTRIBUTE_DIRECTORY);
	CHECK(CreateFileA("dir\\file.txt", GENERIC_WRITE, 0, NULL, CREATE_NEW,
	    0, NULL) == INVALID_HANDLE_VALUE &&
	    GetLastError() == ERROR_FILE_EXISTS);
	CHECK(CreateFileA("dir\\none", GENERIC_READ, 0, NULL, OPEN_EXISTING,
	    0, NULL) == INVALID_HANDLE_VALUE &&
	    GetLastError() == ERROR_FILE_NOT_FOUND);
	CHECK(CreateFileA("none\\none", GENERIC_READ, 0, NULL, OPEN_EXISTING,
	    0, NULL) == INVALID_HANDLE_VALUE &&
	    GetLastError() == ERROR_PATH_NOT_FOUND);

	CHECK(CopyFileA("Dir\\File.txt", "Dir\\Copy.txt", TRUE));
	CHECK(!CopyFileA("Dir\\File.txt", "Dir\\Copy.txt", TRUE));
	CHECK(MoveFileA("Dir\\Copy.txt", "Dir\\Moved.dat"));
	CHECK(!MoveFileA("Dir\\File.txt", "Dir\\Moved.dat"));
	CHECK(MoveFileExA("Dir\\Moved.dat", "Dir\\again.TXT",
	    MOVEFILE_REPLACE_EXISTING));

	h = FindFirstFileA("Dir\\*.txt", &fd);
	CHECK(h != INVALID_HANDLE_VALUE);
	for (i = 1; FindNextFileA(h, &fd); i++)
		CHECK(fd.nFileSizeLow == 9);
	CHECK(i == 2 && GetLastError() == ERROR_NO_MORE_FILES);
	CHECK(FindClose(h));
	h = FindFirstFileA("Dir\\*", &fd);
	for (i = 1; FindNextFileA(h, &fd); i++)
		;
	CHECK(i == 4);
	FindClose(h);
	CHECK(FindFirstFileA("Dir\\*.c", &fd) == INVALID_HANDLE_VALUE &&
	    GetLastError() == ERROR_FILE_NOT_FOUND);

	CHECK(GetFullPathNameA("Dir\\..\\x.y", sizeof(b), b, &p) > 6 &&
	    b[1] == ':' && !strcmp(p, "x.y") && strstr(b, "..") == NULL);
	CHECK(GetCurrentDirectoryA(sizeof(b), b) && SetCurrentDirectoryA("dir")
	    && GetCurrentDirectoryA(sizeof(b2), b2) &&
	    strlen(b2) == strlen(b) + 4 && SetCurrentDirectoryA(b));
	CHECK(GetTempPathA(sizeof(b), b) && b[strlen(b) - 1] == '\\');
	CHECK(GetTempFileNameA(".", "abc", 0, b) && DeleteFileA(b));

	h = CreateFileA("Dir\\File.txt", FILE_WRITE_ATTRIBUTES | GENERIC_WRITE,
	    0, NULL, OPEN_EXISTING, 0, NULL);
	memset(&st, 0, sizeof(st));
	st.wYear = 2001, st.wMonth = 9, st.wDay = 9, st.wHour = 1;
	CHECK(SystemTimeToFileTime(&st, &ft));
	CHECK(SetFileTime(h, NULL, NULL, &ft));
	CHECK(GetFileTime(h, NULL, NULL, &ft2) && !CompareFileTime(&ft, &ft2));
	CHECK(FileTimeToSystemTime(&ft2, &st) && st.wDayOfWeek == 0 &&
	    st.wYear == 2001 && st.wHour == 1);
	CloseHandle(h);

	/* Two handles for one open file, and one that deletes it. */
	h = CreateFileA("Dir\\gone", GENERIC_WRITE, FILE_SHARE_DELETE, NULL,
	    CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
	CHECK(DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &h2,
	    0, FALSE, DUPLICATE_SAME_ACCESS));
	CHECK(CloseHandle(h));
	CHECK(WriteFile(h2, "x", 1, &n, NULL));
	CHECK(CloseHandle(h2));
	CHECK(GetFileAttributesA("Dir\\gone") == INVALID_FILE_ATTRIBUTES);

	CHECK(!RemoveDirectoryA("Dir") && GetLastError() == ERROR_DIR_NOT_EMPTY);
	CHECK(DeleteFileA("Dir\\File.txt") && DeleteFileA("Dir\\AGAIN.txt"));
	CHECK(!DeleteFileA("Dir\\File.txt"));
	CHECK(RemoveDirectoryA("Dir"));
	h = CreateFileA("NUL", GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
	CHECK(h != INVALID_HANDLE_VALUE && WriteFile(h, "x", 1, &n, NULL));
	CloseHandle(h);
}

static void
wide_names(void)
{
	static const wchar_t name[] = { 0x43f, 0x440, 0x438, 0x20ac, '.', 't', 0 };
	static const wchar_t upper[] = { 0x41f, 0x420, 0x418, 0x20ac, '.', 'T', 0 };
	WIN32_FIND_DATAW fd;
	char b[32];
	wchar_t w[32];
	HANDLE h = CreateFileW(name, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0,
	    NULL);

	CHECK(h != INVALID_HANDLE_VALUE);
	CloseHandle(h);
	CHECK(GetFileAttributesW(upper) != INVALID_FILE_ATTRIBUTES);
	h = FindFirstFileW(L"*.t", &fd);
	CHECK(h != INVALID_HANDLE_VALUE && !lstrcmpW(fd.cFileName, name));
	FindClose(h);
	CHECK(DeleteFileW(name));
	CHECK(WideCharToMultiByte(CP_UTF8, 0, name, -1, b, 32, NULL, NULL) == 12);
	CHECK(MultiByteToWideChar(CP_UTF8, 0, b, -1, w, 32) == 7 &&
	    !lstrcmpW(w, name));
	CHECK(MultiByteToWideChar(CP_UTF8, 0, b, -1, w, 3) == 0 &&
	    GetLastError() == ERROR_INSUFFICIENT_BUFFER);
	CHECK(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, "\xff", 1, w,
	    3) == 0 && GetLastError() == ERROR_NO_UNICODE_TRANSLATION);
}

static void
memory(void)
{
	HANDLE heap = GetProcessHeap();
	MEMORY_BASIC_INFORMATION mi;
	SYSTEM_INFO si;
	char *p, *q;
	DWORD old;
	int i;

	GetSystemInfo(&si);
	CHECK(si.dwPageSize == 4096 && si.dwAllocationGranularity == 65536 &&
	    si.dwNumberOfProcessors >= 1);
	p = VirtualAlloc(NULL, 1 << 20, MEM_RESERVE, PAGE_NOACCESS);
	CHECK(p != NULL && ((ULONG_PTR)p & 0xffff) == 0);
	q = VirtualAlloc(p + 0x10000, 0x3000, MEM_COMMIT, PAGE_READWRITE);
	CHECK(q == p + 0x10000);
	for (i = 0; i < 0x3000; i++)
		if (q[i] != 0)
			break;
	CHECK(i == 0x3000);
	memset(q, 1, 0x3000);
	CHECK(VirtualProtect(q, 0x1000, PAGE_READONLY, &old) &&
	    old == PAGE_READWRITE);
	CHECK(VirtualQuery(q, &mi, sizeof(mi)) == sizeof(mi) &&
	    mi.State == MEM_COMMIT && mi.AllocationBase == p &&
	    mi.Protect == PAGE_READONLY);
	CHECK(VirtualQuery(p, &mi, sizeof(mi)) && mi.State == MEM_RESERVE);
	CHECK(VirtualFree(p, 0, MEM_RELEASE));
	CHECK(VirtualAlloc(NULL, (SIZE_T)1 << 44, MEM_COMMIT, PAGE_READWRITE) ==
	    NULL);

	p = HeapAlloc(heap, HEAP_ZERO_MEMORY, 1000);
	CHECK(p != NULL && p[999] == 0 && HeapSize(heap, 0, p) == 1000);
	memset(p, 7, 1000);
	p = HeapReAlloc(heap, HEAP_ZERO_MEMORY, p, 100000);
	CHECK(p != NULL && p[999] == 7 && p[1000] == 0 && p[99999] == 0);
	CHECK(HeapFree(heap, 0, p));
	heap = HeapCreate(0, 0, 0);
	CHECK(heap != NULL && HeapAlloc(heap, 0, 10) != NULL &&
	    HeapDestroy(heap));
}

static void
objects(void)
{
	HANDLE e = CreateEventA(NULL, FALSE, FALSE, NULL),
	    s = CreateSemaphoreA(NULL, 1, 2, NULL),
	    m = CreateMutexA(NULL, TRUE, NULL), v[2];
	CRITICAL_SECTION cs;
	DWORD slot, t;
	LONG was;
	LARGE_INTEGER a, b, f;

	CHECK(WaitForSingleObject(e, 0) == WAIT_TIMEOUT);
	t = GetTickCount();
	CHECK(WaitForSingleObject(e, 50) == WAIT_TIMEOUT);
	CHECK(GetTickCount() - t >= 40);
	CHECK(SetEvent(e) && WaitForSingleObject(e, INFINITE) == 0 &&
	    WaitForSingleObject(e, 0) == WAIT_TIMEOUT);
	CHECK(WaitForSingleObject(s, 0) == 0 &&
	    WaitForSingleObject(s, 0) == WAIT_TIMEOUT);
	CHECK(ReleaseSemaphore(s, 2, &was) && was == 0 &&
	    !ReleaseSemaphore(s, 1, NULL));
	v[0] = e, v[1] = s;
	CHECK(WaitForMultipleObjects(2, v, FALSE, 100) == 1);
	CHECK(WaitForSingleObject(m, 0) == 0 && ReleaseMutex(m) &&
	    ReleaseMutex(m) && !ReleaseMutex(m));
	CloseHandle(e), CloseHandle(s), CloseHandle(m);

	InitializeCriticalSection(&cs);
	EnterCriticalSection(&cs);
	EnterCriticalSection(&cs);
	CHECK(TryEnterCriticalSection(&cs));
	LeaveCriticalSection(&cs);
	LeaveCriticalSection(&cs);
	LeaveCriticalSection(&cs);
	DeleteCriticalSection(&cs);

	slot = TlsAlloc();
	CHECK(slot != TLS_OUT_OF_INDEXES && TlsGetValue(slot) == NULL &&
	    TlsSetValue(slot, &cs) && TlsGetValue(slot) == &cs && TlsFree(slot));
	QueryPerformanceFrequency(&f);
	QueryPerformanceCounter(&a);
	Sleep(30);
	QueryPerformanceCounter(&b);
	CHECK((b.QuadPart - a.QuadPart) * 1000 / f.QuadPart >= 20);
}

static void
the_rest(void)
{
	char b[256];
	DWORD n;
	HMODULE k = GetModuleHandleA("kernel32"), me = GetModuleHandleA(NULL);

	CHECK(k != NULL && GetProcAddress(k, "ExitProcess") != NULL &&
	    GetProcAddress(k, "NoSuchThing") == NULL &&
	    GetLastError() == ERROR_PROC_NOT_FOUND);
	CHECK(LoadLibraryA("no-such.dll") == NULL &&
	    GetLastError() == ERROR_MOD_NOT_FOUND);
	CHECK(*(WORD *)me == IMAGE_DOS_SIGNATURE);
	CHECK(GetModuleFileNameA(NULL, b, sizeof(b)) && strstr(b, ".exe"));
	CHECK(SetEnvironmentVariableA("Ab", "1 2") &&
	    GetEnvironmentVariableA("aB", b, 256) == 3 && !strcmp(b, "1 2"));
	CHECK(ExpandEnvironmentStringsA("<%ab%%none%>", b, 256) == 12 &&
	    !strcmp(b, "<1 2%none%>"));
	CHECK(SetEnvironmentVariableA("Ab", NULL) &&
	    GetEnvironmentVariableA("Ab", b, 256) == 0 &&
	    GetLastError() == ERROR_ENVVAR_NOT_FOUND);
	n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM |
	    FORMAT_MESSAGE_IGNORE_INSERTS, NULL, 2, 0, b, sizeof(b), NULL);
	CHECK(n > 10 && b[n - 1] == '\n');
	CHECK(GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) != FILE_TYPE_UNKNOWN);
	CHECK(GetCurrentProcessId() > 0 && GetVersion() != 0);
	n = sizeof(b);
	CHECK(GetComputerNameA(b, &n) && n == strlen(b));
	n = sizeof(b);
	CHECK(GetUserNameA(b, &n) && n == strlen(b) + 1);
}

int
main(void)
{
	files();
	wide_names();
	memory();
	objects();
	the_rest();
	printf("%d checks, %d failed\n", seen, bad);
	return bad != 0;
}
