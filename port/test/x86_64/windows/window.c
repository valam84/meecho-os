/*
 * An ordinary Windows program with a window: controls, painting, a timer, a
 * message box.  What the user does with it is printed, for the stand.
 */
#ifndef UNICODE
#define UNICODE
#endif
#include <windows.h>
#include <stdio.h>

enum { HELLO = 101, NAME, MANY, BIG, RED, GREEN, NOTES, GREETING };
static HWND name, greeting, big, notes;
static COLORREF color = RGB(200, 40, 40);
static int ticks, pressed_x = -1, pressed_y;
static const RECT canvas = { 340, 20, 620, 240 };

static HWND
control(HWND w, const wchar_t *class, const wchar_t *text, DWORD style, int x,
    int y, int cx, int cy, int id)
{
	HWND h = CreateWindowEx(style & WS_BORDER ? WS_EX_CLIENTEDGE : 0,
	    class, text, WS_CHILD | WS_VISIBLE | (style & ~WS_BORDER), x, y,
	    cx, cy, w, (HMENU)(INT_PTR)id, GetModuleHandle(NULL), NULL);

	SendMessage(h, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT),
	    0);
	return h;
}

static void
paint(HWND w)
{
	PAINTSTRUCT ps;
	HDC dc = BeginPaint(w, &ps), mem = CreateCompatibleDC(dc);
	int cx = canvas.right - canvas.left, cy = canvas.bottom - canvas.top;
	HBITMAP bm = CreateCompatibleBitmap(dc, cx, cy);
	HGDIOBJ was = SelectObject(mem, bm), pen, brush;
	RECT r = { 0, 0, cx, cy };
	POINT star[5] = { { 210, 20 }, { 240, 110 }, { 165, 52 }, { 255, 52 },
	    { 180, 110 } };
	int i;

	/* As programs do it: draw aside, then copy. */
	FillRect(mem, &r, (HBRUSH)GetStockObject(WHITE_BRUSH));
	brush = SelectObject(mem, CreateSolidBrush(color));
	pen = SelectObject(mem, CreatePen(PS_SOLID, 3, RGB(40, 40, 60)));
	Ellipse(mem, 15, 15, 135, 135);
	Polygon(mem, star, 5);
	DeleteObject(SelectObject(mem, pen));
	DeleteObject(SelectObject(mem, brush));
	for (i = 0; i <= 10; i++) {
		MoveToEx(mem, 15 + i * 25, 210, NULL);
		LineTo(mem, 15 + i * 25, 210 - i * i / 2);
	}
	SetBkMode(mem, TRANSPARENT);
	TextOut(mem, 15, 145, L"GDI: круг, звезда, линии", 24);
	if (pressed_x >= 0) {
		SetPixel(mem, pressed_x, pressed_y, 0);
		Rectangle(mem, pressed_x - 4, pressed_y - 4, pressed_x + 5,
		    pressed_y + 5);
	}
	FrameRect(mem, &r, (HBRUSH)GetStockObject(GRAY_BRUSH));
	BitBlt(dc, canvas.left, canvas.top, cx, cy, mem, 0, 0, SRCCOPY);
	SelectObject(mem, was);
	DeleteObject(bm);
	DeleteDC(mem);
	EndPaint(w, &ps);
}

static LRESULT CALLBACK
proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
	wchar_t text[200], who[100];
	char out[400];

	switch (msg) {
	case WM_CREATE:
		control(w, L"STATIC", L"Как вас зовут?", 0, 20, 22, 120, 20, 0);
		name = control(w, L"EDIT", L"", WS_BORDER | WS_TABSTOP |
		    ES_AUTOHSCROLL, 20, 44, 290, 24, NAME);
		control(w, L"BUTTON", L"Поздороваться", WS_TABSTOP |
		    BS_DEFPUSHBUTTON, 20, 80, 140, 28, HELLO);
		control(w, L"BUTTON", L"Окно сообщения", WS_TABSTOP, 170, 80,
		    140, 28, MANY);
		big = control(w, L"BUTTON", L"Большими буквами", WS_TABSTOP |
		    BS_AUTOCHECKBOX, 20, 120, 200, 20, BIG);
		control(w, L"BUTTON", L"Красный", WS_TABSTOP | WS_GROUP |
		    BS_AUTORADIOBUTTON, 20, 146, 100, 20, RED);
		control(w, L"BUTTON", L"Зелёный", BS_AUTORADIOBUTTON, 130, 146,
		    100, 20, GREEN);
		CheckDlgButton(w, RED, BST_CHECKED);
		greeting = control(w, L"STATIC", L"", WS_GROUP, 20, 176, 290,
		    20, GREETING);
		notes = control(w, L"EDIT",
		    L"Несколько строк.\r\nHello from Windows.", WS_BORDER |
		    WS_TABSTOP | ES_MULTILINE | ES_WANTRETURN, 20, 200, 290,
		    140, NOTES);
		SetFocus(name);
		SetTimer(w, 1, 500, NULL);
		return 0;
	case WM_TIMER:
		ticks++;
		return 0;
	case WM_COMMAND:
		switch (LOWORD(wp)) {
		case HELLO:
			GetWindowText(name, who, 100);
			swprintf(text, 200, L"Здравствуйте, %ls!",
			    who[0] ? who : L"незнакомец");
			if (SendMessage(big, BM_GETCHECK, 0, 0) == BST_CHECKED)
				CharUpper(text);
			SetWindowText(greeting, text);
			WideCharToMultiByte(CP_UTF8, 0, text, -1, out, 400,
			    NULL, NULL);
			printf("said: %s\n", out);
			break;
		case MANY:
			printf("answer: %d\n", MessageBox(w,
			    L"Это окно сообщения из программы Windows.\n"
			    L"Всё ли видно?", L"Вопрос", MB_YESNO |
			    MB_ICONQUESTION));
			break;
		case RED: case GREEN:
			color = LOWORD(wp) == RED ? RGB(200, 40, 40) :
			    RGB(40, 150, 60);
			printf("color: %s\n", LOWORD(wp) == RED ? "red" :
			    "green");
			InvalidateRect(w, &canvas, FALSE);
			break;
		}
		fflush(stdout);
		return 0;
	case WM_LBUTTONDOWN:
		pressed_x = (short)LOWORD(lp) - canvas.left;
		pressed_y = (short)HIWORD(lp) - canvas.top;
		printf("mouse: %d %d\n", (short)LOWORD(lp),
		    (short)HIWORD(lp));
		fflush(stdout);
		InvalidateRect(w, &canvas, FALSE);
		return 0;
	case WM_SIZE:
		printf("size: %d %d\n", LOWORD(lp), HIWORD(lp));
		fflush(stdout);
		MoveWindow(notes, 20, 200, 290, HIWORD(lp) - 220, TRUE);
		return 0;
	case WM_PAINT:
		paint(w);
		return 0;
	case WM_DESTROY:
		PostQuitMessage(5);
		return 0;
	}
	return DefWindowProc(w, msg, wp, lp);
}

int WINAPI
wWinMain(HINSTANCE inst, HINSTANCE prev, wchar_t *line, int show)
{
	WNDCLASSEX c = { sizeof(c), CS_HREDRAW | CS_VREDRAW, proc, 0, 0, inst,
	    LoadIcon(NULL, IDI_APPLICATION), LoadCursor(NULL, IDC_ARROW),
	    (HBRUSH)(COLOR_BTNFACE + 1), NULL, L"MeechoWindow", NULL };
	RECT r = { 0, 0, 640, 360 };
	HWND w;
	MSG m;

	if (!RegisterClassEx(&c))
		return 1;
	AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
	w = CreateWindow(L"MeechoWindow", L"Программа Windows",
	    WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
	    r.right - r.left, r.bottom - r.top, NULL, NULL, inst, NULL);
	if (w == NULL)
		return 2;
	ShowWindow(w, show);
	UpdateWindow(w);
	while (GetMessage(&m, NULL, 0, 0) > 0)
		if (!IsDialogMessage(w, &m)) {
			TranslateMessage(&m);
			DispatchMessage(&m);
		}
	printf("the end: %d, ticks %s\n", (int)m.wParam, ticks > 0 ? "yes" :
	    "no");
	return (int)m.wParam;
}
