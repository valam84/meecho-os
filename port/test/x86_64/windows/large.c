#define _WIN32_WINNT 0x0601
#define UNICODE
#include <windows.h>
#include <bcrypt.h>
#include <commctrl.h>
#include <shlwapi.h>
#include <stdio.h>
#include <string.h>

static int checks, bad;
#define CHECK(x) do { checks++; if (!(x)) { bad++; \
	printf("line %d: %s\n", __LINE__, #x); } } while (0)

static void
hash(const WCHAR *name, const char *expected)
{
	BCRYPT_ALG_HANDLE alg = NULL;
	BCRYPT_HASH_HANDLE h = NULL;
	DWORD size = 0, len = 0, got = 0;
	BYTE *buf, digest[64];
	char hex[129];
	unsigned i;

	CHECK(!BCryptOpenAlgorithmProvider(&alg, name, NULL, 0));
	CHECK(!BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, (BYTE *)&size,
	    sizeof(size), &got, 0) && got == 4 && size);
	CHECK(!BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, (BYTE *)&len,
	    sizeof(len), &got, 0) && got == 4 && len * 2 == strlen(expected));
	buf = malloc(size);
	CHECK(!BCryptCreateHash(alg, &h, buf, size, NULL, 0, 0));
	CHECK(!BCryptHashData(h, (BYTE *)"a", 1, 0));
	CHECK(!BCryptHashData(h, (BYTE *)"bc", 2, 0));
	CHECK(len <= 64 && !BCryptFinishHash(h, digest, len, 0));
	for (i = 0; i < len && i < 64; i++)
		sprintf(hex + 2*i, "%02x", digest[i]);
	CHECK(len && !strcmp(hex, expected));
	CHECK(!BCryptDestroyHash(h));
	CHECK(!BCryptCloseAlgorithmProvider(alg, 0));
	free(buf);
}

static int order, init;

static LRESULT CALLBACK
first(int code, WPARAM w, LPARAM l)
{
	if (code == HC_ACTION && ((MSG *)l)->message == WM_APP)
		order = order * 10 + 1;
	return CallNextHookEx(NULL, code, w, l);
}

static LRESULT CALLBACK
second(int code, WPARAM w, LPARAM l)
{
	if (code == HC_ACTION && ((MSG *)l)->message == WM_APP)
		order = order * 10 + 2;
	return CallNextHookEx(NULL, code, w, l);
}

static INT_PTR CALLBACK
dialog(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
	if (msg == WM_INITDIALOG)
		init = lp;
	return FALSE;
}

static void
tabs(HWND parent)
{
	HWND h = CreateWindowW(WC_TABCONTROLW, L"", WS_CHILD, 0, 0, 80, 40,
	    parent, NULL, GetModuleHandleW(NULL), NULL);
	TCITEMW item = { .mask = TCIF_TEXT | TCIF_PARAM | TCIF_IMAGE,
	    .pszText = L"Document", .iImage = 2, .lParam = 0x123456789LL };

	CHECK(h && TabCtrl_InsertItem(h, 0, &item) == 0);
	item = (TCITEMW){ .mask = TCIF_PARAM | TCIF_IMAGE };
	CHECK(TabCtrl_GetItem(h, 0, &item) && item.lParam == 0x123456789LL &&
	    item.iImage == 2);
	item.mask = TCIF_PARAM;
	item.lParam = 99;
	CHECK(TabCtrl_SetItem(h, 0, &item));
	item.lParam = 0;
	CHECK(TabCtrl_GetItem(h, 0, &item) && item.lParam == 99);
	CHECK(DestroyWindow(h));
}

static void
contexts(void)
{
	ACTIVATION_CONTEXT_BASIC_INFORMATION info;
	ULONG_PTR cookie, nested;
	SIZE_T needed = 0;

	CHECK(QueryActCtxW(QUERY_ACTCTX_FLAG_USE_ACTIVE_ACTCTX |
	    QUERY_ACTCTX_FLAG_NO_ADDREF, NULL, NULL, ActivationContextBasicInformation,
	    &info, sizeof(info), &needed));
	CHECK(needed == sizeof(info));
	CHECK(ActivateActCtx(info.hActCtx, &cookie));
	CHECK(ActivateActCtx(info.hActCtx, &nested));
	CHECK(DeactivateActCtx(0, nested));
	CHECK(DeactivateActCtx(0, cookie));
}

static void
windows(void)
{
	DWORD id = GetCurrentThreadId(), n;
	HHOOK a = SetWindowsHookExW(WH_GETMESSAGE, first, NULL, id);
	HHOOK b = SetWindowsHookExW(WH_GETMESSAGE, second, NULL, id);
	HWND h, c;
	MSG m;
	HDESK desktop = GetThreadDesktop(id);
	WCHAR buf[64];
	COMBOBOXINFO info = { .cbSize = sizeof(info) };
	ACCEL acc = { FVIRTKEY, 'Q', 56 }, copy;
	HACCEL table = CreateAcceleratorTableW(&acc, 1);
	DWORD data[8] = { 0 };
	DLGTEMPLATE *t = (DLGTEMPLATE *)data;

	CHECK(a && b);
	CHECK(PostThreadMessageW(id, WM_APP, 0, 0));
	CHECK(PeekMessageW(&m, NULL, WM_APP, WM_APP, PM_REMOVE) && order == 21);
	CHECK(UnhookWindowsHookEx(b));
	CHECK(PostThreadMessageW(id, WM_APP, 0, 0));
	CHECK(PeekMessageW(&m, NULL, WM_APP, WM_APP, PM_REMOVE) && order == 211);
	CHECK(UnhookWindowsHookEx(a));
	CHECK(desktop && GetUserObjectInformationW(desktop, UOI_NAME, buf,
	    sizeof(buf), &n) && n > 2 && buf[0]);
	CHECK(CopyAcceleratorTableW(table, NULL, 0) == 1);
	CHECK(CopyAcceleratorTableW(table, &copy, 1) == 1 && copy.cmd == 56);
	CHECK(DestroyAcceleratorTable(table));
	t->cx = 160;
	t->cy = 100;
	h = CreateDialogIndirectParamW(GetModuleHandleW(NULL), t, NULL, dialog, 42);
	CHECK(h && init == 42 && GetLastActivePopup(h) == h);
	c = CreateWindowW(L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWN,
	    10, 10, 120, 80, h, NULL, NULL, NULL);
	CHECK(c && GetComboBoxInfo(c, &info) && info.hwndCombo == c);
	CHECK(ChildWindowFromPointEx(h, (POINT){ 15, 15 }, 0) == c);
	CHECK(AddClipboardFormatListener(h));
	CHECK(RemoveClipboardFormatListener(h));
	tabs(h);
	CHECK(DestroyWindow(h));
}

int WINAPI GdipCreatePath(int, void **);
int WINAPI GdipAddPathArcI(void *, int, int, int, int, float, float);
int WINAPI GdipClosePathFigure(void *);
int WINAPI GdipFillPath(void *, void *, void *);
int WINAPI GdipDrawPath(void *, void *, void *);
int WINAPI GdipDeletePath(void *);
int WINAPI GdiplusStartup(ULONG_PTR *, const void *, void *);
void WINAPI GdiplusShutdown(ULONG_PTR);
int WINAPI GdipCreateFromHDC(HDC, void **);
int WINAPI GdipCreatePen1(DWORD, float, int, void **);
int WINAPI GdipCreateSolidFill(DWORD, void **);
int WINAPI GdipDrawLineI(void *, void *, int, int, int, int);
int WINAPI GdipFillRectangleI(void *, void *, int, int, int, int);
int WINAPI GdipDeleteGraphics(void *);
int WINAPI GdipDeletePen(void *);
int WINAPI GdipDeleteBrush(void *);

static void
draw(void)
{
	DWORD input[6] = { 1 };
	ULONG_PTR token;
	HDC dc = CreateCompatibleDC(NULL);
	HBITMAP bm = CreateBitmap(20, 20, 1, 32, NULL);
	HGDIOBJ save = SelectObject(dc, bm);
	void *g, *p, *b, *path;

	CHECK(!GdiplusStartup(&token, input, NULL));
	CHECK(!GdipCreateFromHDC(dc, &g));
	CHECK(!GdipCreatePen1(0xffff0000, 1, 2, &p));
	CHECK(!GdipCreateSolidFill(0xff0000ff, &b));
	CHECK(!GdipFillRectangleI(g, b, 0, 0, 20, 20));
	CHECK(!GdipDrawLineI(g, p, 2, 5, 18, 5));
	CHECK(!GdipCreatePath(0, &path));
	CHECK(!GdipAddPathArcI(path, 10, 10, 8, 8, 0, 360));
	CHECK(!GdipClosePathFigure(path));
	CHECK(!GdipFillPath(g, b, path));
	CHECK(!GdipDrawPath(g, p, path));
	CHECK(!GdipDeletePath(path));
	CHECK(!GdipDeleteBrush(b));
	CHECK(!GdipDeletePen(p));
	CHECK(!GdipDeleteGraphics(g));
	CHECK(GetPixel(dc, 4, 5) == RGB(255, 0, 0));
	CHECK(GetPixel(dc, 4, 10) == RGB(0, 0, 255));
	GdiplusShutdown(token);
	SelectObject(dc, save);
	DeleteObject(bm);
	DeleteDC(dc);
}

int
main(void)
{
	WCHAR buf[260];
	BYTE a[64], b[64];
	CONTEXT context = { 0 };
	WORD type;
	const WCHAR *text = L"pre%WINRUN_ABC%";

	CHECK(SetEnvironmentVariableW(L"WINRUN_ABC", L"ABC"));
	CHECK(ExpandEnvironmentStringsW(text, NULL, 0) == 7);
	CHECK(ExpandEnvironmentStringsW(text, buf, 32) == 7 && !lstrcmpW(buf, L"preABC"));
	hash(BCRYPT_MD5_ALGORITHM, "900150983cd24fb0d6963f7d28e17f72");
	hash(BCRYPT_SHA1_ALGORITHM, "a9993e364706816aba3e25717850c26c9cd0d89d");
	hash(BCRYPT_SHA256_ALGORITHM, "ba7816bf8f01cfea414140de5dae2223"
	    "b00361a396177a9cb410ff61f20015ad");
	CHECK(PathCanonicalizeW(buf, L"C:\\foo\\..\\file") && !lstrcmpW(buf, L"C:\\file"));
	CHECK(PathCombineW(buf, L"C:\\foo", L"bar") && !lstrcmpW(buf, L"C:\\foo\\bar"));
	CHECK(PathAppendW(buf, L"baz") && !lstrcmpW(buf, L"C:\\foo\\bar\\baz"));
	CHECK(GetStringTypeExW(0x409, CT_CTYPE1, L"A", 1, &type) && (type & C1_UPPER));
	CHECK(LCMapStringW(0x409, LCMAP_SORTKEY | NORM_IGNORECASE, L"abc", -1,
	    (WCHAR *)a, sizeof(a)) > 0);
	CHECK(LCMapStringW(0x409, LCMAP_SORTKEY | NORM_IGNORECASE, L"ABC", -1,
	    (WCHAR *)b, sizeof(b)) > 0 && !strcmp((char *)a, (char *)b));
	RtlCaptureContext(&context);
	CHECK(context.Rip && context.Rsp && (context.ContextFlags & CONTEXT_INTEGER));
	contexts();
	InitCommonControls();
	windows();
	draw();
	printf("%d checks, %d failed\n", checks, bad);
	return bad != 0;
}
