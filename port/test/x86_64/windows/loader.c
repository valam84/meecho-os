/* Compare the normal ABI with Wine. "shift" deliberately violates it. */
#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <commctrl.h>
#include <stdio.h>

static LRESULT CALLBACK
sub(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data)
{
	if (msg == WM_APP) {
		printf("sub %d %d\n", (int)id, (int)data);
		RemoveWindowSubclass(h, sub, id);
		return data + DefSubclassProc(h, msg, wp, lp);
	}
	return DefSubclassProc(h, msg, wp, lp);
}

static void
controls(HMODULE m)
{
	static const char *names[] = { "InitCommonControls", "SetWindowSubclass",
	    "GetWindowSubclass", "RemoveWindowSubclass", "DefSubclassProc" };
	INITCOMMONCONTROLSEX init = { sizeof(init), ICC_WIN95_CLASSES };
	DWORD_PTR data = 0;
	int i, found;
	HWND h;

	for (i = 0; i < 5; i++) {
		FARPROC p = GetProcAddress(m, names[i]);
		printf("%s %d\n", names[i], p && p == GetProcAddress(m,
		    MAKEINTRESOURCEA(i ? 409 + i : 17)));
	}
	InitCommonControls();
	printf("init %d\n", !!InitCommonControlsEx(&init));
	init.dwSize--;
	printf("bad size %d\n", !!InitCommonControlsEx(&init));
	h = CreateWindowW(L"Static", L"", 0, 0, 0, 80, 30, NULL, NULL,
	    GetModuleHandleW(NULL), NULL);
	SetWindowSubclass(h, sub, 1, 3);
	SetWindowSubclass(h, sub, 2, 4);
	SetWindowSubclass(h, sub, 1, 5);
	found = GetWindowSubclass(h, sub, 1, &data);
	printf("get %d %d\n", !!found, (int)data);
	printf("chain %d\n", (int)SendMessageW(h, WM_APP, 0, 0));
	printf("removed %d\n", !GetWindowSubclass(h, sub, 1, &data));
	DestroyWindow(h);
}

static void
progress(void)
{
	HWND h = CreateWindowW(PROGRESS_CLASSW, L"", 0, 0, 0, 80, 16,
	    NULL, NULL, GetModuleHandle(NULL), NULL);
	PBRANGE range = { 0 };

	SendMessage(h, PBM_SETRANGE32, -10, 30);
	SendMessage(h, PBM_GETRANGE, 0, (LPARAM)&range);
	printf("range %d %d %d\n", !!h, range.iLow, range.iHigh);
	SendMessage(h, PBM_SETPOS, 20, 0);
	SendMessage(h, PBM_SETSTEP, 3, 0);
	printf("step %d", (int)SendMessage(h, PBM_STEPIT, 0, 0));
	printf(" %d", (int)SendMessage(h, PBM_GETPOS, 0, 0));
	SendMessage(h, PBM_DELTAPOS, 100, 0);
	printf(" %d\n", (int)SendMessage(h, PBM_GETPOS, 0, 0));
	DestroyWindow(h);
}

static void
palette(void)
{
	HDC dc = CreateCompatibleDC(NULL);
	HBITMAP bm = CreateBitmap(2, 2, 1, 32, NULL);
	HGDIOBJ old = SelectObject(dc, bm);
	int n;

	for (n = 101; n <= 103; n++) {
		HICON i = LoadImageA(GetModuleHandle(NULL), MAKEINTRESOURCEA(n),
		    IMAGE_ICON, 2, 2, 0);
		printf("palette %d %d", n,
		    DrawIconEx(dc, 0, 0, i, 2, 2, 0, NULL, DI_NORMAL));
		printf(" %06lx %06lx\n", GetPixel(dc, 0, 0), GetPixel(dc, 1, 0));
		DestroyIcon(i);
	}
	SelectObject(dc, old);
	DeleteObject(bm);
	DeleteDC(dc);
}

static void
radio(void)
{
	HMENU h = CreatePopupMenu();
	int i;

	for (i = 0; i < 4; i++)
		AppendMenuW(h, MF_STRING, 100 + i, L"item");
	printf("radio %d", !!CheckMenuRadioItem(h, 100, 102, 101, MF_BYCOMMAND));
	printf(" %d", !!(GetMenuState(h, 101, 0) & MF_CHECKED));
	printf(" %d", !!CheckMenuRadioItem(h, 1, 3, 2, MF_BYPOSITION));
	for (i = 0; i < 4; i++)
		printf(" %d", !!(GetMenuState(h, i, MF_BYPOSITION) & MF_CHECKED));
	puts("");
	DestroyMenu(h);
}

/* At function entry rsp is 8 mod 16. Reserve the home area and two
 * stack arguments, deliberately leaving rsp 8 mod 16 for both calls. */
extern void shift(char *, const char *, int, int);
__asm__(".text\nshift:\n"
    "subq $48,%rsp\n"
    "movq $3,32(%rsp)\nmovq $4,40(%rsp)\n"
    "call *__imp_wsprintfA(%rip)\n"
    "movl %eax,%ecx\ncall *__imp_ExitProcess(%rip)\nud2\n");

int
main(int argc, char **argv)
{
	char buf[MAX_PATH];
	const char *path = "C:\\Windows\\System32\\comctl32.dll";
	const WCHAR *wide = L"C:\\Windows\\System32\\comctl32.dll";
	HMODULE m, a = NULL, w = NULL;
	UINT n;

	if (argc > 1 && !strcmp(argv[1], "shift"))
		shift(buf, "%d:%d:%d:%d", 1, 2);
	if (argc > 1 && !strcmp(argv[1], "probe")) {
		static const char *dlls[] = {
		    "imm32", "uxtheme", "dwmapi", "cryptui", "ncrypt", "credui",
		    "wintrust", "cabinet", "winsta", "gdiplus", "sensapi",
		    "wininet", "oleacc", "ktmw32"
		};
		unsigned i;

		for (i = 0; i < sizeof(dlls) / sizeof(*dlls); i++) {
			m = LoadLibraryA(dlls[i]);
			if (!m || GetProcAddress(m, "NoSuchFunction") ||
			    GetLastError() != ERROR_PROC_NOT_FOUND)
				return 1;
		}
		return LoadLibraryW(L"missing-private.dll") != NULL ||
		    GetLastError() != ERROR_MOD_NOT_FOUND;
	}
	m = LoadLibraryW(wide);
	printf("load %d %d %d %d\n", !!m, m == LoadLibraryA(path),
	    m == LoadLibraryExW(wide, NULL, 0), m == LoadLibraryExA(path, NULL, 0));
	GetModuleHandleExA(0, path, &a);
	GetModuleHandleExW(0, wide, &w);
	printf("module %d %d %d %d\n", m == GetModuleHandleA(path),
	    m == GetModuleHandleW(wide), m == a, m == w);
	n = GetWindowsDirectoryA(buf, sizeof(buf));
	printf("windir %u %u %d\n", n, GetWindowsDirectoryA(NULL, 0),
	    !lstrcmpiA(buf, "C:\\Windows"));
	printf("attach %d\n", !AttachConsole(ATTACH_PARENT_PROCESS));
	printf("sta %lx\n", CoInitialize(NULL));
	printf("again %lx\n", CoInitializeEx(NULL, COINIT_APARTMENTTHREADED));
	CoUninitialize();
	printf("changed %lx\n", CoInitializeEx(NULL, COINIT_MULTITHREADED));
	CoUninitialize();
	printf("mta %lx\n", CoInitializeEx(NULL, COINIT_MULTITHREADED));
	CoUninitialize();
	controls(m);
	radio();
	progress();
	palette();
	return 0;
}
