#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <ole2.h>
#include <shlwapi.h>
#include <commdlg.h>
#include <cderr.h>
#include <commctrl.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int bad, count;
#define CHECK(x) do { count++; if (!(x)) { bad++; \
	printf("line %d: %s\n", __LINE__, #x); } } while (0)
#define PATHA "Software\\MeechoWinrunTest"
#define PATHW L"Software\\MeechoWinrunTest"

static void
registry(void)
{
	HKEY k = NULL, sub = NULL;
	DWORD type, size, disp, v = 17;
	char b[32];
	WCHAR text[32];

	RegDeleteTreeW(HKEY_CURRENT_USER, PATHW);
	CHECK(!RegCreateKeyExW(HKEY_CURRENT_USER, PATHW, 0, NULL, 0,
	    KEY_ALL_ACCESS, NULL, &k, &disp) && disp == REG_CREATED_NEW_KEY);
	CHECK(!RegCreateKeyExA(k, "group", 0, NULL, 0, KEY_ALL_ACCESS,
	    NULL, &sub, &disp));
	CHECK(!RegSetValueExA(sub, "word", 0, REG_SZ, (BYTE *)"abc", 4));
	size = 0;
	CHECK(!RegQueryValueExW(sub, L"WORD", NULL, &type, NULL, &size) &&
	    type == REG_SZ && size == 8);
	size = 2;
	CHECK(RegQueryValueExA(sub, "word", NULL, &type, (BYTE *)b, &size) ==
	    ERROR_MORE_DATA && size == 4);
	size = sizeof(b);
	CHECK(!RegGetValueA(k, "GROUP", "word", RRF_RT_REG_SZ,
	    &type, b, &size) && !strcmp(b, "abc"));
	size = 32;
	CHECK(!RegEnumValueW(sub, 0, text, &size, NULL, &type, NULL, NULL)
	    && size == 4 && !lstrcmpW(text, L"word"));
	size = 32;
	CHECK(!RegEnumKeyExW(k, 0, text, &size, NULL, NULL, NULL, NULL)
	    && size == 5 && !lstrcmpW(text, L"group"));
	CHECK(!RegDeleteValueW(sub, L"word"));
	CHECK(!RegSetValueExW(sub, NULL, 0, REG_DWORD, (BYTE *)&v, sizeof(v)));
	CHECK(!RegCloseKey(sub));
	CHECK(!RegOpenKeyExW(k, L"group", 0, KEY_READ, &sub));
	size = 4;
	v = 0;
	CHECK(!RegGetValueW(sub, NULL, NULL, RRF_RT_DWORD, NULL, &v, &size) && v == 17);
	RegCloseKey(sub);
	CHECK(!RegOpenKeyExA(k, "group", 0, KEY_READ, &sub));
	RegCloseKey(sub);
	CHECK(!RegDeleteKeyW(k, L"group"));
	CHECK(RegOpenKeyExA(k, "group", 0, KEY_READ, &sub) == ERROR_FILE_NOT_FOUND);
	RegCloseKey(k);
	CHECK(!RegDeleteTreeW(HKEY_CURRENT_USER, PATHW));
}

/* Run two copies with different prefixes and check every value afterwards. */
static int
writer(char prefix)
{
	HKEY k;
	char name[16];
	DWORD i, v, n;

	if (RegCreateKeyExA(HKEY_CURRENT_USER, PATHA, 0, NULL, 0,
	    KEY_ALL_ACCESS, NULL, &k, NULL))
		return 1;
	for (i = 0; i < 64; i++) {
		sprintf(name, "%c%lu", prefix ? prefix : "ab"[i % 2], i / 2);
		if (prefix) {
			v = i / 2;
			if (RegSetValueExA(k, name, 0, REG_DWORD, (BYTE *)&v, 4))
				return 2;
		} else {
			n = 4;
			if (RegGetValueA(k, NULL, name, RRF_RT_DWORD, NULL, &v, &n) ||
			    v != i / 2)
				return 3;
		}
	}
	RegCloseKey(k);
	return !prefix && RegDeleteTreeW(HKEY_CURRENT_USER, PATHW);
}

static void
version(void)
{
	char path[MAX_PATH];
	WCHAR name[MAX_PATH];
	VS_FIXEDFILEINFO *fi;
	char *s;
	WCHAR *w;
	UINT n;
	DWORD len;
	void *data;

	GetModuleFileNameA(NULL, path, MAX_PATH);
	GetModuleFileNameW(NULL, name, MAX_PATH);
	len = GetFileVersionInfoSizeA(path, NULL);
	CHECK(len && GetFileVersionInfoSizeW(name, NULL));
	data = malloc(len);
	if (!len || !data)
		return;
	CHECK(GetFileVersionInfoA(path, 0, len, data));
	CHECK(VerQueryValueA(data, "\\", (void **)&fi, &n) &&
	    n == sizeof(*fi) && fi->dwFileVersionMS == 0x40003);
	CHECK(VerQueryValueA(data, "\\StringFileInfo\\040904b0\\FileDescription",
	    (void **)&s, &n) && !strcmp(s, "Settings test"));
	free(data);
	len = GetFileVersionInfoSizeW(name, NULL);
	data = malloc(len);
	CHECK(GetFileVersionInfoW(name, 0, len, data));
	CHECK(VerQueryValueW(data, L"\\StringFileInfo\\040904b0\\FileDescription",
	    (void **)&w, &n) && !lstrcmpW(w, L"Settings test"));
	CHECK(!VerQueryValueW(data, L"\\absent", (void **)&w, &n));
	free(data);
}

static void
status(void)
{
	int parts[] = { 64, -1 }, readback[2];
	HWND h, bar;
	WCHAR buf[32];
	char text[32];

	InitCommonControls();
	h = CreateWindowW(L"Static", L"", 0, 0, 0, 200, 90, NULL, NULL, NULL, NULL);
	bar = CreateWindowW(STATUSCLASSNAMEW, L"", WS_CHILD, 0, 0, 0, 0,
	    h, NULL, NULL, NULL);
	CHECK(h && bar);
	CHECK(SendMessageW(bar, SB_SETPARTS, 2, (LPARAM)parts));
	CHECK(SendMessageW(bar, SB_GETPARTS, 2, (LPARAM)readback) == 2 &&
	    readback[0] == 64 && readback[1] == -1);
	CHECK(SendMessageW(bar, SB_SETTEXTW, 0, (LPARAM)L"left"));
	CHECK(SendMessageA(bar, SB_GETTEXTA, 0, (LPARAM)text) == 4 && !strcmp(text, "left"));
	CHECK(SendMessageA(bar, SB_SETTEXTA, 1, (LPARAM)"right"));
	CHECK(SendMessageW(bar, SB_GETTEXTW, 1, (LPARAM)buf) == 5 && !lstrcmpW(buf, L"right"));
	DragAcceptFiles(h, TRUE);
	CHECK(GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_ACCEPTFILES);
	DragAcceptFiles(h, FALSE);
	CHECK(!(GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_ACCEPTFILES));
	DestroyWindow(h);
}

static void
paths(void)
{
	WCHAR path[260] = L"C:\\foo\\x.abc", *last;
	WORD h, l, s;
	OSVERSIONINFOEXW info = { .dwOSVersionInfoSize = sizeof(info) };
	DWORDLONG mask = 0;
	DWORD n = 0;
	SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *cpus;
	OPENFILENAMEW invalid = {0};

	CHECK(PathFindFileNameW(path) == path + 7);
	CHECK(PathFindExtensionW(path) == path + 8);
	CHECK(PathMatchSpecW(path, L"*.txt;*.ABC"));
	CHECK(!PathMatchSpecW(path, L"*.exe"));
	PathRemoveExtensionW(path);
	CHECK(!lstrcmpW(path, L"C:\\foo\\x"));
	CHECK(PathRemoveFileSpecW(path) && !lstrcmpW(path, L"C:\\foo"));
	CHECK(PathIsNetworkPathW(L"\\\\server\\share"));
	GetModuleFileNameW(NULL, path, 260);
	CHECK(PathFileExistsW(path));
	CHECK(SearchPathW(NULL, L"settings", L".exe", 260, path, &last)
	    && !lstrcmpiW(last, L"settings.exe"));
	ColorRGBToHLS(RGB(255, 0, 0), &h, &l, &s);
	CHECK(h == 0 && l == 120 && s == 240 && ColorHLSToRGB(h, l, s) == 255);
	VER_SET_CONDITION(mask, VER_MAJORVERSION, VER_GREATER_EQUAL);
	VER_SET_CONDITION(mask, VER_MINORVERSION, VER_GREATER_EQUAL);
	info.dwMajorVersion = 5;
	info.dwMinorVersion = 2;
	CHECK(VerifyVersionInfoW(&info, VER_MAJORVERSION | VER_MINORVERSION, mask));
	info.dwMajorVersion = 88;
	CHECK(!VerifyVersionInfoW(&info, VER_MAJORVERSION | VER_MINORVERSION, mask)
	    && GetLastError() == ERROR_OLD_WIN_VERSION);
	CHECK(!GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &n)
	    && GetLastError() == ERROR_INSUFFICIENT_BUFFER && n >= 48);
	cpus = malloc(n);
	CHECK(cpus && GetLogicalProcessorInformationEx(RelationProcessorCore, cpus, &n)
	    && cpus->Processor.GroupCount && cpus->Processor.GroupMask[0].Mask);
	free(cpus);
	CHECK(!GetOpenFileNameW(&invalid) && CommDlgExtendedError() == CDERR_STRUCTSIZE);
}

/* Interactive. Press Enter to accept the pre-filled file name. */
static int
picker(int save)
{
	WCHAR name[260] = L"settings.exe", title[260];
	OPENFILENAMEW f = { .lStructSize = sizeof(f), .lpstrFile = name,
	    .nMaxFile = 260, .lpstrFileTitle = title, .nMaxFileTitle = 260,
	    .lpstrFilter = L"Programs\0*.exe\0", .Flags = OFN_NOCHANGEDIR };

	if (!(save ? GetSaveFileNameW(&f) : GetOpenFileNameW(&f)))
		return 1;
	return lstrcmpiW(title, L"settings.exe") || lstrcmpiW(name + f.nFileOffset,
	    title) || lstrcmpiW(name + f.nFileExtension, L"exe");
}

static void
formats(void)
{
	SYSTEMTIME in = { 2024, 2, 0, 29, 21, 4, 11 }, local;
	TIME_ZONE_INFORMATION tz = { .Bias = -120 };
	WCHAR out[64];
	FILE *file = fopen("profile-test.ini", "w");

	CHECK(GetDateFormatW(0x409, 0, &in, L"yyyy-MM-dd", out, 64) == 11 &&
	    !lstrcmpW(out, L"2024-02-29"));
	CHECK(GetTimeFormatW(0x409, 0, &in, L"HH:mm:ss", out, 64) == 9 &&
	    !lstrcmpW(out, L"21:04:11"));
	CHECK(SystemTimeToTzSpecificLocalTime(&tz, &in, &local) && local.wHour == 23);
	CHECK(file != NULL);
	if (!file)
		return;
	fputs("[one]\nN=13\n[two]\nother=1\n", file);
	fclose(file);
	CHECK(GetPrivateProfileIntW(L"one", L"n", 0, L".\\profile-test.ini") == 13);
	CHECK(GetPrivateProfileSectionNamesW(out, 64, L".\\profile-test.ini") == 8 &&
	    !lstrcmpW(out, L"one") && !lstrcmpW(out + 4, L"two") && !out[8]);
	DeleteFileW(L"profile-test.ini");
	CHECK(SetDllDirectoryW(L".") && SetDllDirectoryW(NULL));
	CHECK(SetSearchPathMode(BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE));
}

static void
icons(void)
{
	HICON a = LoadIconW(NULL, MAKEINTRESOURCEW(32512)), b, c;
	ICONINFO info;
	LOGPALETTE log = { 0x300, 1, { { 9, 17, 3, 0 } } };
	PALETTEENTRY e;
	HPALETTE p;
	HDC dc = CreateCompatibleDC(NULL);

	HINSTANCE self = GetModuleHandleW(NULL);
	HCURSOR cur = LoadCursorW(self, MAKEINTRESOURCEW(221));
	HCURSOR own = LoadImageA(self, MAKEINTRESOURCEA(221), IMAGE_CURSOR, 32, 32, 0);
	HCURSOR old;

	CHECK(cur && LoadCursorA(self, MAKEINTRESOURCEA(221)) == cur);
	CHECK(own && own != cur);
	if (own && GetIconInfo(own, &info)) {
		CHECK(!info.fIcon && info.xHotspot == 3 && info.yHotspot == 5);
		DeleteObject(info.hbmMask);
		if (info.hbmColor)
			DeleteObject(info.hbmColor);
		old = SetCursor(own);
		CHECK(GetCursor() == own && SetCursor(old) == own);
		CHECK(DestroyCursor(own));
	} else
		CHECK(FALSE);
	CHECK(a && (b = CopyIcon(a)) != NULL && a != b);
	if (a && b && GetIconInfo(b, &info)) {
		CHECK(info.fIcon && info.hbmMask && info.hbmColor);
		c = CreateIconIndirect(&info);
		DeleteObject(info.hbmMask);
		DeleteObject(info.hbmColor);
		CHECK(c && DestroyIcon(b) && DestroyIcon(c));
	} else
		CHECK(FALSE);
	p = CreatePalette(&log);
	CHECK(p && GetPaletteEntries(p, 0, 1, &e) == 1 && e.peGreen == 17);
	CHECK(DeleteObject(p));
	CHECK(SetLayout(dc, LAYOUT_RTL) == 0 && (GetLayout(dc) & LAYOUT_RTL));
	DeleteDC(dc);
}

static int seen;
static BOOL CALLBACK
page(WCHAR *name)
{
	seen++;
	return FALSE;
}

int
main(int argc, char **argv)
{
	char buf[32];
	WCHAR out[32];
	CPINFOEXW cp;
	SID_IDENTIFIER_AUTHORITY auth = SECURITY_NT_AUTHORITY;
	PSID sid = NULL;
	HGLOBAL p;
	HCURSOR text, old;
	void *mem;
	HDC dc;
	SIZE ext;
	int fits, widths[3];
	ATOM a, b;

	if (argc > 1 && (!strcmp(argv[1], "open") || !strcmp(argv[1], "save")))
		return picker(argv[1][0] == 's');
	if (argc > 1)
		return writer(argv[1][0] == '-' ? 0 : argv[1][0]);
	a = GlobalAddAtomW(L"MeechoTestAtom");
	b = GlobalAddAtomW(L"meechotestatom");
	CHECK(a >= 0xc000 && a == b);
	CHECK(!GlobalDeleteAtom(a) && !GlobalDeleteAtom(b));
	formats();
	icons();
	paths();
	status();
	registry();
	version();
	CHECK(MulDiv(-5, 1, 2) == -3 && MulDiv(1, 2, 0) == -1);
	CHECK(GetLocaleInfoA(0x409, LOCALE_SDECIMAL, buf, 32) == 2 && buf[0] == '.');
	CHECK(GetLocaleInfoEx(L"en-US", LOCALE_SISO639LANGNAME, out, 32) == 3);
	CHECK(LocaleNameToLCID(L"en-US", 0) == 0x409);
	CHECK(LCIDToLocaleName(0x409, out, 32, 0) && !lstrcmpiW(out, L"en-US"));
	CHECK(SetThreadLocale(0x409) && GetThreadLocale() == 0x409);
	CHECK(SetThreadUILanguage(0x409) == 0x409);
	CHECK(GetCPInfoExW(CP_UTF8, 0, &cp) && cp.CodePage == 65001 && cp.MaxCharSize == 4);
	CHECK(EnumSystemCodePagesW(page, CP_INSTALLED) && seen == 1);
	CHECK(AllocateAndInitializeSid(&auth, 2, 32, 544, 0, 0, 0, 0, 0, 0, &sid));
	CHECK(sid && ((SID *)sid)->SubAuthority[1] == 544 && !FreeSid(sid));
	CHECK(SUCCEEDED(OleInitialize(NULL)));
	mem = CoTaskMemAlloc(42);
	CHECK(mem != NULL);
	CoTaskMemFree(mem);
	OleUninitialize();
	p = GlobalAlloc(GMEM_FIXED, 35);
	CHECK(p && GlobalSize(p) >= 35);
	GlobalFree(p);
	CHECK(wsprintfW(out, L"%s %d", L"wide", 12) == 7 && !lstrcmpW(out, L"wide 12"));
	text = LoadCursorA(NULL, IDC_IBEAM);
	old = SetCursor(text);
	CHECK(text && GetCursor() == text && SetCursor(old) == text);
	CHECK(LoadImageA(NULL, IDC_HAND, IMAGE_CURSOR, 0, 0, LR_SHARED) != NULL);
	dc = CreateCompatibleDC(NULL);
	CHECK(GetTextExtentExPointA(dc, "ABC", 3, 1000, &fits, widths, &ext) &&
	    fits == 3 && widths[2] == ext.cx);
	DeleteDC(dc);
	CHECK(GetDialogBaseUnits() != 0);
	CHECK(SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS));
	printf("%d checks, %d failed\n", count, bad);
	return bad != 0;
}
