/*
 * What a window program can ask of user32 and gdi32 and see in the answer:
 * drawing into a bitmap, regions, the order of messages, the controls.  It
 * prints everything; run.py --wine makes the text to compare with.
 */
#ifndef UNICODE
#define UNICODE
#endif
#include <windows.h>
#include <stdio.h>
#include <string.h>

static HINSTANCE inst;

/* ---- drawing ---- */

#define W 40
#define H 20
static DWORD *bits;
static HDC dc;

static void
clean(void)
{
	GdiFlush();
	for (int i = 0; i < W * H; i++)
		bits[i] = 0xffffff;
}

static void
show(const char *what)
{
	GdiFlush();
	printf("%s\n", what);
	for (int y = 0; y < H; y++) {
		char s[W + 1];

		for (int x = 0; x < W; x++)
			switch (bits[y * W + x] & 0xffffff) {
			case 0xffffff: s[x] = '.'; break;
			case 0: s[x] = '#'; break;
			case 0xff0000: s[x] = 'r'; break;
			case 0x00ff00: s[x] = 'g'; break;
			case 0x0000ff: s[x] = 'b'; break;
			default: s[x] = '?';
			}
		s[W] = 0;
		for (int x = W - 1; x >= 0 && s[x] == '.'; x--)
			s[x] = 0;
		printf("|%s\n", s);
	}
	clean();
}

static void
drawing(void)
{
	BITMAPINFO bi = { { sizeof(bi.bmiHeader), W, -H, 1, 32, BI_RGB } };
	HBITMAP bm, old;
	HBRUSH red = CreateSolidBrush(RGB(255, 0, 0));
	HBRUSH green = CreateSolidBrush(RGB(0, 255, 0));
	HPEN blue = CreatePen(PS_SOLID, 1, RGB(0, 0, 255));
	HPEN thick = CreatePen(PS_SOLID, 3, RGB(0, 0, 255));
	HRGN a, b, c;
	RECT r;
	POINT p[8] = { { 2, 2 }, { 30, 4 }, { 20, 17 }, { 5, 12 } };
	POINT q[5] = { { 20, 0 }, { 27, 19 }, { 9, 7 }, { 31, 7 }, { 13, 19 } };
	int i, s;

	dc = CreateCompatibleDC(NULL);
	bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
	old = SelectObject(dc, bm);
	clean();

	SetRect(&r, 3, 2, 12, 8);
	printf("FillRect %d\n", FillRect(dc, &r, red) != 0);
	FrameRect(dc, (SetRect(&r, 15, 2, 30, 10), &r), green);
	SetRect(&r, 1, 12, 39, 18);
	InvertRect(dc, &r);
	show("rects");

	SelectObject(dc, red);
	SelectObject(dc, blue);
	Rectangle(dc, 2, 2, 20, 12);
	SelectObject(dc, GetStockObject(NULL_BRUSH));
	Rectangle(dc, 22, 2, 38, 12);
	SelectObject(dc, GetStockObject(NULL_PEN));
	SelectObject(dc, green);
	Rectangle(dc, 5, 14, 20, 19);
	show("Rectangle");

	SelectObject(dc, blue);
	MoveToEx(dc, 1, 1, NULL);
	LineTo(dc, 38, 10);
	LineTo(dc, 30, 19);
	LineTo(dc, 2, 15);
	LineTo(dc, 1, 1);
	MoveToEx(dc, 10, 18, NULL);
	LineTo(dc, 10, 5);
	show("lines");

	for (i = 0; i < 8; i++) {
		static const POINT to[] = { { 6, 3 }, { 3, 6 }, { -3, 6 },
		    { -6, 3 }, { -6, -3 }, { -3, -6 }, { 3, -6 }, { 6, -3 } };

		MoveToEx(dc, 9, 10, NULL);
		LineTo(dc, 9 + to[i].x, 10 + to[i].y);
		MoveToEx(dc, 28 + to[i].x, 10 + to[i].y, NULL);
		LineTo(dc, 28, 10);
	}
	show("lines through halves");

	SelectObject(dc, red);
	Polygon(dc, p, 4);
	show("Polygon");
	SetPolyFillMode(dc, ALTERNATE);
	Polygon(dc, q, 5);
	show("star, alternate");
	SetPolyFillMode(dc, WINDING);
	Polygon(dc, q, 5);
	show("star, winding");
	Polyline(dc, p, 4);
	show("Polyline");

	SelectObject(dc, thick);
	Rectangle(dc, 5, 4, 30, 16);
	show("a thick Rectangle");
	SelectObject(dc, blue);

	for (i = R2_BLACK; i <= R2_WHITE; i++) {
		SetROP2(dc, i);
		clean();
		bits[5] = 0x123456;
		MoveToEx(dc, 3, 0, NULL);
		LineTo(dc, 9, 0);
		GdiFlush();
		printf("rop2 %d: %06lx %06lx\n", i, bits[4] & 0xffffff,
		    bits[5] & 0xffffff);
	}
	SetROP2(dc, R2_COPYPEN);
	clean();

	SelectObject(dc, red);
	PatBlt(dc, 2, 2, 10, 5, PATCOPY);
	PatBlt(dc, 5, 4, 10, 5, PATINVERT);
	PatBlt(dc, 20, 2, 5, 5, BLACKNESS);
	BitBlt(dc, 4, 12, 24, 6, dc, 1, 3, SRCCOPY);
	show("PatBlt, BitBlt");
	FillRect(dc, (SetRect(&r, 1, 1, 4, 4), &r), red);
	SetPixel(dc, 2, 2, RGB(0, 255, 0));
	SetStretchBltMode(dc, COLORONCOLOR);
	StretchBlt(dc, 8, 1, 20, 15, dc, 0, 0, 5, 5, SRCCOPY);
	show("StretchBlt");
	StretchBlt(dc, 0, 0, 1, 1, dc, 0, 0, 1, 1, SRCAND);

	SaveDC(dc);
	SetViewportOrgEx(dc, 5, 3, NULL);
	IntersectClipRect(dc, 0, 0, 10, 10);
	FillRect(dc, (SetRect(&r, -5, 2, 30, 5), &r), green);
	printf("clip %d", GetClipBox(dc, &r));
	printf(" %ld %ld %ld %ld\n", r.left, r.top, r.right, r.bottom);
	ExcludeClipRect(dc, 3, 3, 6, 6);
	printf("clip %d\n", GetClipBox(dc, &r));
	FillRect(dc, (SetRect(&r, 0, 0, 30, 30), &r), red);
	RestoreDC(dc, -1);
	printf("clip %d", GetClipBox(dc, &r));
	printf(" %ld %ld %ld %ld\n", r.left, r.top, r.right, r.bottom);
	show("clipping");

	SetMapMode(dc, MM_ANISOTROPIC);
	SetWindowExtEx(dc, 100, 100, NULL);
	SetViewportExtEx(dc, 40, 20, NULL);
	SetWindowOrgEx(dc, 10, 10, NULL);
	FillRect(dc, (SetRect(&r, 20, 20, 80, 90), &r), red);
	p[0].x = 50; p[0].y = 60;
	LPtoDP(dc, p, 1);
	printf("LPtoDP %ld %ld\n", p[0].x, p[0].y);
	DPtoLP(dc, p, 1);
	printf("DPtoLP %ld %ld\n", p[0].x, p[0].y);
	SetMapMode(dc, MM_TEXT);
	SetWindowOrgEx(dc, 0, 0, NULL);
	show("a mapping");

	a = CreateRectRgn(2, 2, 20, 10);
	b = CreateRectRgn(10, 5, 30, 18);
	c = CreateRectRgn(0, 0, 0, 0);
	for (i = RGN_AND; i <= RGN_COPY; i++) {
		s = CombineRgn(c, a, b, i);
		GetRgnBox(c, &r);
		printf("CombineRgn %d: %d, %ld %ld %ld %ld, %d%d%d\n", i, s,
		    r.left, r.top, r.right, r.bottom, PtInRegion(c, 3, 3),
		    PtInRegion(c, 12, 7), PtInRegion(c, 29, 17));
	}
	CombineRgn(c, a, b, RGN_XOR);
	FillRgn(dc, c, green);
	printf("offset %d\n", OffsetRgn(c, 3, 1));
	FrameRgn(dc, c, red, 1, 1);
	show("regions");
	printf("equal %d %d\n", EqualRgn(a, b), EqualRgn(a, a));
	printf("empty %d\n", CombineRgn(c, a, a, RGN_DIFF));

	printf("GetPixel %06lx %06lx\n", GetPixel(dc, 0, 0),
	    GetPixel(dc, -1, 0));
	{
		BITMAP m;
		LOGPEN lp;
		LOGBRUSH lb;

		printf("GetObject %d", GetObject(bm, sizeof(m), &m));
		printf(" %ld %ld %d\n", m.bmWidth, m.bmHeight, m.bmBitsPixel);
		printf("GetObject %d", GetObject(thick, sizeof(lp), &lp));
		printf(" %u %ld %06lx\n", lp.lopnStyle, lp.lopnWidth.x,
		    lp.lopnColor);
		printf("GetObject %d", GetObject(red, sizeof(lb), &lb));
		printf(" %u %06lx\n", lb.lbStyle, lb.lbColor);
		printf("type %lu %lu %lu %lu\n", GetObjectType(bm),
		    GetObjectType(red), GetObjectType(blue), GetObjectType(dc));
	}
	printf("DeleteObject %d", DeleteObject(red));
	printf(" %d\n", DeleteObject(a));
	SelectObject(dc, old);
	DeleteObject(bm);
	DeleteDC(dc);
}

/* ---- messages ---- */

static int quiet, depth;
static HWND one, two;

static const char *
name_of(HWND h)
{
	return h == NULL ? "none" : h == one ? "one" : h == two ? "two" : "new";
}

static const struct { UINT m; const char *name; } known[] = {
	{ WM_NCCREATE, "NCCREATE" }, { WM_CREATE, "CREATE" },
	{ WM_NCDESTROY, "NCDESTROY" }, { WM_DESTROY, "DESTROY" },
	{ WM_SHOWWINDOW, "SHOWWINDOW" }, { WM_SIZE, "SIZE" },
	{ WM_MOVE, "MOVE" }, { WM_SETFOCUS, "SETFOCUS" },
	{ WM_KILLFOCUS, "KILLFOCUS" }, { WM_ENABLE, "ENABLE" },
	{ WM_WINDOWPOSCHANGING, "WINDOWPOSCHANGING" },
	{ WM_WINDOWPOSCHANGED, "WINDOWPOSCHANGED" },
	{ WM_SETTEXT, "SETTEXT" }, { WM_GETTEXT, "GETTEXT" },
	{ WM_CLOSE, "CLOSE" }, { WM_COMMAND, "COMMAND" },
	{ WM_PARENTNOTIFY, "PARENTNOTIFY" }, { WM_TIMER, "TIMER" },
	{ WM_STYLECHANGING, "STYLECHANGING" },
	{ WM_STYLECHANGED, "STYLECHANGED" },
	{ WM_PAINT, "PAINT" }, { WM_ERASEBKGND, "ERASEBKGND" },
	{ WM_CAPTURECHANGED, "CAPTURECHANGED" }, { WM_KEYDOWN, "KEYDOWN" },
	{ WM_CHAR, "CHAR" }, { WM_USER, "USER" }, { WM_USER + 1, "USER+1" },
	{ WM_USER + 2, "USER+2" }, { WM_LBUTTONDOWN, "LBUTTONDOWN" },
	{ WM_CONTEXTMENU, "CONTEXTMENU" }, { WM_NCCALCSIZE, "NCCALCSIZE" },
	{ WM_GETMINMAXINFO, "GETMINMAXINFO" },
};

static LRESULT CALLBACK
proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
	LRESULT r;
	unsigned i;

	for (i = 0; i < sizeof(known) / sizeof(*known); i++)
		if (known[i].m == m)
			break;
	if (!quiet && i < sizeof(known) / sizeof(*known)) {
		printf("%*s%s %s", depth * 2 + 2, "", name_of(h),
		    known[i].name);
		switch (m) {
		case WM_SIZE: case WM_MOVE:
			printf(" %d %d", (short)LOWORD(lp), (short)HIWORD(lp));
			break;
		case WM_SHOWWINDOW: case WM_ENABLE:
			printf(" %d", (int)wp);
			break;
		case WM_WINDOWPOSCHANGING: case WM_WINDOWPOSCHANGED: {
			WINDOWPOS *p = (WINDOWPOS *)lp;

			printf(" %x", p->flags & 0x17);
			break;
		}
		case WM_SETFOCUS: case WM_KILLFOCUS:
			printf(" %s", name_of((HWND)wp));
			break;
		case WM_SETTEXT:
			printf(" %ls", (wchar_t *)lp);
			break;
		case WM_COMMAND:
			printf(" %d %d", LOWORD(wp), HIWORD(wp));
			break;
		case WM_USER: case WM_USER + 1: case WM_USER + 2: case WM_CHAR:
		case WM_TIMER: case WM_KEYDOWN:
			printf(" %d", (int)wp);
			break;
		}
		printf("\n");
	}
	if (m == WM_USER + 2)
		return wp * 2 + InSendMessage();
	if (m == WM_USER + 1)
		ReplyMessage(77);
	depth++;
	r = DefWindowProc(h, m, wp, lp);
	depth--;
	return r;
}

static int
pump(void)
{
	MSG m;
	int n = 0;

	while (PeekMessage(&m, NULL, 0, 0, PM_REMOVE)) {
		if (m.message == WM_QUIT) {
			printf("  quit %d\n", (int)m.wParam);
			continue;
		}
		TranslateMessage(&m);
		DispatchMessage(&m);
		n++;
	}
	return n;
}

static DWORD WINAPI
sender(void *arg)
{
	DWORD_PTR r = 0;

	(void)arg;
	printf("  sent %d\n", (int)SendMessage(one, WM_USER + 2, 21, 0));
	printf("  sent %d\n", (int)SendMessage(one, WM_USER + 1, 1, 0));
	printf("  in time %d", SendMessageTimeout(one, WM_USER + 2, 4, 0,
	    SMTO_NORMAL, 1000, &r) != 0);
	printf(" %d\n", (int)r);
	PostMessage(one, WM_USER, 99, 0);
	return 0;
}

static void
geometry(const char *what, HWND h)
{
	RECT r, c;

	GetWindowRect(h, &r);
	GetClientRect(h, &c);
	printf("%s: %ld %ld %ld %ld, client %ld %ld\n", what, r.left, r.top,
	    r.right, r.bottom, c.right, c.bottom);
}

static void
messages(void)
{
	WNDCLASSEX c = { sizeof(c) };
	wchar_t text[50];
	HWND h;
	HANDLE t;
	DWORD id;
	MSG m;
	RECT r;
	POINT p;
	ATOM a;

	c.lpfnWndProc = proc;
	c.hInstance = inst;
	c.lpszClassName = L"Watched";
	c.cbWndExtra = 16;
	c.cbClsExtra = 8;
	a = RegisterClassEx(&c);
	printf("class %d, again %d", a != 0, RegisterClassEx(&c));
	printf(" %lu\n", GetLastError());
	printf("no class %d", CreateWindow(L"Nothing", L"", 0, 0, 0, 1, 1, NULL,
	    NULL, inst, NULL) != NULL);
	printf("\n");

	printf("create\n");
	one = CreateWindow(L"Watched", L"First", WS_POPUP, 50, 60, 200, 100,
	    NULL, NULL, inst, NULL);
	printf("child\n");
	two = CreateWindow(L"Watched", L"Second", WS_CHILD | WS_VISIBLE, 10, 20,
	    50, 30, one, (HMENU)7, inst, NULL);
	geometry("one", one);
	geometry("two", two);
	printf("visible %d %d\n", IsWindowVisible(one), IsWindowVisible(two));
	printf("find %d, parent %d, id %d\n", GetDlgItem(one, 7) == two,
	    GetParent(two) == one, GetDlgCtrlID(two));
	printf("style %lx %lx\n", GetWindowLong(one, GWL_STYLE),
	    GetWindowLong(two, GWL_STYLE));

	printf("move\n");
	MoveWindow(two, 15, 25, 60, 30, FALSE);
	printf("the same place\n");
	SetWindowPos(two, NULL, 15, 25, 60, 30, SWP_NOZORDER | SWP_NOACTIVATE);
	printf("only the size\n");
	SetWindowPos(two, NULL, 0, 0, 10, 12, SWP_NOMOVE | SWP_NOZORDER);
	geometry("two", two);
	p.x = p.y = 0;
	ClientToScreen(two, &p);
	printf("at %ld %ld\n", p.x, p.y);
	MapWindowPoints(two, one, &p, 1);
	printf("mapped %ld %ld\n", p.x, p.y);

	printf("hide\n");
	printf("was %d\n", ShowWindow(two, SW_HIDE));
	printf("was %d\n", ShowWindow(two, SW_HIDE));
	printf("show\n");
	printf("was %d\n", ShowWindow(two, SW_SHOW));

	printf("text\n");
	SetWindowText(two, L"Changed");
	printf("length %d\n", GetWindowTextLength(two));
	printf("got %d", GetWindowText(two, text, 5));
	printf(" %ls\n", text);

	printf("enable\n");
	printf("%d", EnableWindow(two, FALSE));
	printf(" %d", IsWindowEnabled(two));
	printf(" %d", EnableWindow(two, FALSE));
	printf(" %d\n", EnableWindow(two, TRUE));

	printf("words %d", (int)SetWindowLongPtr(two, 0, 5));
	printf(" %d", (int)SetWindowLongPtr(two, 0, 6));
	printf(" %d", (int)GetWindowLongPtr(two, 0));
	SetLastError(0);
	printf(" %d", (int)GetWindowLongPtr(two, 9));
	printf(" %lu\n", GetLastError());
	SetProp(two, L"mine", (HANDLE)44);
	printf("prop %d", (int)(INT_PTR)GetProp(two, L"mine"));
	printf(" %d", (int)(INT_PTR)RemoveProp(two, L"MINE"));
	printf(" %d\n", (int)(INT_PTR)GetProp(two, L"mine"));

	printf("queue\n");
	PostMessage(two, WM_USER, 1, 0);
	PostMessage(one, WM_USER, 2, 0);
	PostThreadMessage(GetCurrentThreadId(), WM_USER + 5, 3, 0);
	PostQuitMessage(9);
	PostMessage(two, WM_USER, 4, 0);
	printf("peek %d", PeekMessage(&m, one, 0, 0, PM_NOREMOVE));
	printf(" %d\n", (int)m.wParam);
	printf("status %x\n", HIWORD(GetQueueStatus(QS_POSTMESSAGE)));
	printf("pumped %d\n", pump());
	printf("filter\n");
	PostMessage(two, WM_USER, 1, 0);
	PostMessage(two, WM_USER + 1, 2, 0);
	printf("%d", PeekMessage(&m, NULL, WM_USER + 1, WM_USER + 1,
	    PM_REMOVE));
	printf(" %d\n", (int)m.wParam);
	pump();

	printf("timer\n");
	SetTimer(two, 5, 20, NULL);
	GetMessage(&m, NULL, 0, 0);
	printf("%x %d\n", m.message, (int)m.wParam);
	printf("kill %d", KillTimer(two, 5));
	printf(" %d\n", KillTimer(two, 5));

	printf("another thread\n");
	quiet = 1;
	t = CreateThread(NULL, 0, sender, NULL, 0, &id);
	while (GetMessage(&m, NULL, 0, 0) && m.message != WM_USER)
		DispatchMessage(&m);
	printf("got %d\n", (int)m.wParam);
	WaitForSingleObject(t, INFINITE);
	quiet = 0;

	printf("keys\n");
	PostMessage(two, WM_KEYDOWN, 'A', 0x1e0001);
	pump();

	SetRect(&r, 0, 0, 100, 50);
	printf("union %d", UnionRect(&r, &r, &(RECT){ 90, 40, 120, 60 }));
	printf(" %ld %ld %ld %ld\n", r.left, r.top, r.right, r.bottom);
	printf("subtract %d", SubtractRect(&r, &r, &(RECT){ 0, 0, 50, 70 }));
	printf(" %ld %ld %ld %ld\n", r.left, r.top, r.right, r.bottom);

	printf("child away\n");
	DestroyWindow(two);
	h = two;
	two = NULL;
	printf("is %d", IsWindow(h));
	SetLastError(0);
	printf(" %d", (int)SendMessage(h, WM_USER, 1, 1));
	printf(" %lu\n", GetLastError());
	printf("child again\n");
	two = CreateWindow(L"Watched", L"Second", WS_CHILD | WS_VISIBLE, 10, 20,
	    50, 30, one, (HMENU)7, inst, NULL);
	printf("all away\n");
	DestroyWindow(one);
	one = two = NULL;
	printf("unregister %d\n", UnregisterClass(L"Watched", inst));
}

/* ---- controls ---- */

static LRESULT CALLBACK
owner_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
	if (m == WM_COMMAND && !quiet)
		printf("  command %d %d\n", LOWORD(wp), HIWORD(wp));
	return DefWindowProc(h, m, wp, lp);
}

static void
tell(const char *what, HWND e)
{
	wchar_t text[200];
	DWORD a = 0, b = 0;
	char out[400];
	int i, n = 0;

	GetWindowText(e, text, 200);
	SendMessage(e, EM_GETSEL, (WPARAM)&a, (LPARAM)&b);
	for (i = 0; text[i]; i++)
		if (text[i] < 32 || text[i] > 126)
			n += sprintf(out + n, "<%x>", text[i]);
		else
			out[n++] = text[i];
	out[n] = 0;
	printf("%s: \"%s\" %lu-%lu, lines %d, modified %d, undo %d\n", what,
	    out, a, b, (int)SendMessage(e, EM_GETLINECOUNT, 0, 0),
	    (int)SendMessage(e, EM_GETMODIFY, 0, 0),
	    (int)SendMessage(e, EM_CANUNDO, 0, 0));
}

static void
type(HWND e, const char *s)
{
	for (; *s; s++)
		SendMessage(e, WM_CHAR, (BYTE)*s, 1);
}

static void
controls(void)
{
	WNDCLASS c = { 0 };
	HWND w, b[8], e, s;
	wchar_t line[60];
	int i;

	c.lpfnWndProc = owner_proc;
	c.hInstance = inst;
	c.lpszClassName = L"Owner";
	RegisterClass(&c);
	w = CreateWindow(L"Owner", L"", WS_POPUP, 0, 0, 300, 300, NULL, NULL,
	    inst, NULL);
	b[0] = CreateWindow(L"button", L"Push", WS_CHILD | WS_VISIBLE |
	    BS_PUSHBUTTON, 0, 0, 80, 20, w, (HMENU)10, inst, NULL);
	b[1] = CreateWindow(L"BUTTON", L"Check", WS_CHILD | WS_VISIBLE |
	    BS_AUTOCHECKBOX, 0, 20, 80, 20, w, (HMENU)11, inst, NULL);
	b[2] = CreateWindow(L"Button", L"Three", WS_CHILD | WS_VISIBLE |
	    BS_AUTO3STATE, 0, 40, 80, 20, w, (HMENU)12, inst, NULL);
	for (i = 3; i < 6; i++)
		b[i] = CreateWindow(L"Button", L"Radio", WS_CHILD | WS_VISIBLE |
		    BS_AUTORADIOBUTTON | (i == 3 ? WS_GROUP : 0), 0, 20 * i, 80,
		    20, w, (HMENU)(INT_PTR)(10 + i), inst, NULL);
	b[6] = CreateWindow(L"Button", L"Group", WS_CHILD | WS_VISIBLE |
	    BS_GROUPBOX | WS_GROUP, 0, 120, 80, 20, w, (HMENU)16, inst, NULL);
	b[7] = CreateWindow(L"Button", L"Hand", WS_CHILD | WS_VISIBLE |
	    BS_CHECKBOX, 0, 140, 80, 20, w, (HMENU)17, inst, NULL);
	for (i = 0; i < 8; i++) {
		int n;

		printf("button %d: dialog code %x\n", i,
		    (int)SendMessage(b[i], WM_GETDLGCODE, 0, 0));
		for (n = 0; n < 4; n++) {
			SendMessage(b[i], BM_CLICK, 0, 0);
			printf("  %d\n", (int)SendMessage(b[i], BM_GETCHECK, 0,
			    0));
		}
	}
	printf("radios");
	for (i = 3; i < 6; i++)
		printf(" %d", (int)SendMessage(b[i], BM_GETCHECK, 0, 0));
	printf("\n");
	SendMessage(b[0], WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, 5));
	printf("down %x\n", (int)SendMessage(b[0], BM_GETSTATE, 0, 0) & 4);
	SendMessage(b[0], WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(500, 5));
	printf("off it %x\n", (int)SendMessage(b[0], BM_GETSTATE, 0, 0) & 4);
	SendMessage(b[0], WM_LBUTTONUP, 0, MAKELPARAM(500, 5));

	printf("one line\n");
	e = CreateWindow(L"Edit", L"Hello", WS_CHILD | WS_VISIBLE |
	    ES_AUTOHSCROLL, 100, 0, 150, 20, w, (HMENU)20, inst, NULL);
	SendMessage(e, EM_SETMODIFY, 0, 0);
	tell("new", e);
	type(e, "abc");
	tell("typed", e);
	SendMessage(e, EM_SETSEL, 1, 3);
	tell("selected", e);
	type(e, "X");
	tell("typed over", e);
	SendMessage(e, WM_KEYDOWN, VK_END, 0);
	tell("end", e);
	type(e, "\b\b");
	tell("two back", e);
	SendMessage(e, WM_KEYDOWN, VK_HOME, 0);
	SendMessage(e, WM_KEYDOWN, VK_DELETE, 0);
	tell("delete", e);
	quiet = 1;		/* where Wine is not like Windows */
	printf("undo %d\n", (int)SendMessage(e, EM_UNDO, 0, 0));
	SendMessage(e, EM_SETSEL, 1, 1);
	tell("undone", e);
	SendMessage(e, EM_SETSEL, 0, -1);
	SendMessage(e, EM_REPLACESEL, TRUE, (LPARAM)L"one two");
	tell("replaced", e);
	SendMessage(e, EM_LIMITTEXT, 9, 0);
	type(e, "12345");
	tell("limit", e);
	quiet = 0;
	printf("limit is %d\n", (int)SendMessage(e, EM_GETLIMITTEXT, 0, 0));
	SendMessage(e, EM_SETREADONLY, TRUE, 0);
	type(e, "z");
	tell("read only", e);
	SendMessage(e, EM_SETREADONLY, FALSE, 0);
	SetWindowText(e, L"new text");
	tell("set", e);
	type(e, "\r");
	tell("return", e);
	SendMessage(e, EM_SETPASSWORDCHAR, '*', 0);
	tell("password", e);
	printf("code %x\n", (int)SendMessage(e, WM_GETDLGCODE, 0, 0));
	DestroyWindow(e);

	printf("many lines\n");
	e = CreateWindow(L"Edit", L"first\r\nsecond line\r\n\r\nfourth",
	    WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL |
	    ES_AUTOHSCROLL | ES_WANTRETURN, 100, 30, 150, 100, w, (HMENU)21,
	    inst, NULL);
	SendMessage(e, EM_SETMODIFY, 0, 0);
	tell("new", e);
	for (i = 0; i < 5; i++) {
		int at = (int)SendMessage(e, EM_LINEINDEX, i, 0);

		line[0] = 50;
		line[1] = 0;
		printf("line %d at %d", i, at);
		printf(" long %d", (int)SendMessage(e, EM_LINELENGTH, at, 0));
		printf(" text %d\n", (int)SendMessage(e, EM_GETLINE, i,
		    (LPARAM)line));
	}
	printf("line of 10: %d, of 20: %d\n", (int)SendMessage(e,
	    EM_LINEFROMCHAR, 10, 0), (int)SendMessage(e, EM_LINEFROMCHAR, 20,
	    0));
	SendMessage(e, EM_SETSEL, 9, 9);
	type(e, "\r");
	tell("split", e);
	type(e, "\b");
	tell("joined", e);
	SendMessage(e, WM_KEYDOWN, VK_DOWN, 0);
	SendMessage(e, WM_KEYDOWN, VK_DOWN, 0);
	SendMessage(e, WM_KEYDOWN, VK_HOME, 0);
	tell("down, down, home", e);
	SendMessage(e, WM_KEYDOWN, VK_UP, 0);
	tell("up", e);
	SendMessage(e, WM_KEYDOWN, VK_LEFT, 0);
	tell("left", e);
	SendMessage(e, WM_KEYDOWN, VK_DELETE, 0);
	tell("delete", e);
	SendMessage(e, EM_SETSEL, 0, 5);
	SendMessage(e, WM_CUT, 0, 0);
	tell("cut", e);
	SendMessage(e, EM_SETSEL, 5, 5);
	SendMessage(e, WM_PASTE, 0, 0);
	tell("paste", e);
	printf("code %x\n", (int)SendMessage(e, WM_GETDLGCODE, 0, 0));

	s = CreateWindow(L"Static", L"Label", WS_CHILD | WS_VISIBLE, 0, 200,
	    80, 20, w, (HMENU)30, inst, NULL);
	printf("static: code %x\n", (int)SendMessage(s, WM_GETDLGCODE, 0, 0));
	printf("next tab");
	for (s = NULL, i = 0; i < 4; i++) {
		s = GetNextDlgTabItem(w, s, FALSE);
		printf(" %d", s != NULL ? GetDlgCtrlID(s) : -1);
	}
	SetWindowLong(b[1], GWL_STYLE, GetWindowLong(b[1], GWL_STYLE) |
	    WS_TABSTOP);
	SetWindowLong(b[7], GWL_STYLE, GetWindowLong(b[7], GWL_STYLE) |
	    WS_TABSTOP);
	printf("\nnext tab");
	for (s = NULL, i = 0; i < 4; i++) {
		s = GetNextDlgTabItem(w, s, FALSE);
		printf(" %d", s != NULL ? GetDlgCtrlID(s) : -1);
	}
	printf("\nnext in group");
	for (s = b[3], i = 0; i < 4; i++) {
		s = GetNextDlgGroupItem(w, s, i == 3);
		printf(" %d", GetDlgCtrlID(s));
	}
	printf("\n");
	SetDlgItemInt(w, 30, -12, TRUE);
	printf("int %d", (int)GetDlgItemInt(w, 30, &i, TRUE));
	printf(" %d\n", i);
	DestroyWindow(w);
}

int
main(void)
{
	inst = GetModuleHandle(NULL);
	drawing();
	messages();
	controls();
	printf("the end\n");
	return 0;
}
