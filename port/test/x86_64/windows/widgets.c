/* Win32 resource and control semantics. Run the same PE under Wine. */
#define UNICODE
#include <windows.h>
#include <stdio.h>

#define ID(n) MAKEINTRESOURCE(n)
static HINSTANCE app;
static int notices;
static INT_PTR CALLBACK
dialog(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
	WCHAR s[64];

	if (msg == WM_INITDIALOG) {
		GetWindowText(h, s, 64);
		printf("init %ls %ld\n", s, (long)lp);
		if (lp == 33) {
			SetDlgItemText(h, 205, L"typed");
			GetDlgItemText(h, 205, s, 64);
			printf("modal edit %ls\n", s);
			EndDialog(h, 77);
		}
		return TRUE;
	}
	if (msg == WM_HSCROLL && lp)
		printf("scroll key %u id %d\n", LOWORD(wp), GetDlgCtrlID((HWND)lp));
	if (msg == WM_COMMAND && (LOWORD(wp) == 201 || LOWORD(wp) == 202)) {
		printf("notify %u %u\n", LOWORD(wp), HIWORD(wp));
		notices++;
	}
	return FALSE;
}

static void
choices(HWND h, int combo)
{
	WCHAR text[64];
	int a, b, i, n;
	UINT add = combo ? CB_ADDSTRING : LB_ADDSTRING;
	UINT set = combo ? CB_SETCURSEL : LB_SETCURSEL;
	UINT get = combo ? CB_GETCURSEL : LB_GETCURSEL;
	UINT count = combo ? CB_GETCOUNT : LB_GETCOUNT;
	UINT find = combo ? CB_FINDSTRING : LB_FINDSTRING;
	UINT del = combo ? CB_DELETESTRING : LB_DELETESTRING;

	a = SendMessage(h, add, 0, (LPARAM)L"Pear");
	b = SendMessageA(h, add, 0, (LPARAM)"Apple");
	i = SendMessage(h, combo ? CB_INSERTSTRING : LB_INSERTSTRING, 1,
	    (LPARAM)L"Lime");
	printf("%s add %d %d %d count %ld\n", combo ? "combo" : "list",
	    a, b, i, (long)SendMessage(h, count, 0, 0));
	i = SendMessage(h, find, -1, (LPARAM)L"li");
	SendMessage(h, set, i, 0);
	SendMessage(h, combo ? CB_SETITEMDATA : LB_SETITEMDATA, i, 12345);
	n = SendMessage(h, combo ? CB_GETLBTEXT : LB_GETTEXT, i, (LPARAM)text);
	printf("item %ld %d %ls %ld\n", (long)SendMessage(h, get, 0, 0),
	    n, text, (long)SendMessage(h, combo ? CB_GETITEMDATA :
	    LB_GETITEMDATA, i, 0));
	if (combo) {
		GetWindowText(h, text, 64);
		printf("selected %ls\n", text);
	}
	n = SendMessage(h, del, 0, 0);
	printf("delete %d %ld %ld\n", n, (long)SendMessage(h, get, 0, 0),
	    (long)SendMessage(h, del, 20, 0));
	SendMessage(h, WM_KEYDOWN, VK_DOWN, 1);
	printf("down %ld\n", (long)SendMessage(h, get, 0, 0));
	SendMessage(h, combo ? CB_RESETCONTENT : LB_RESETCONTENT, 0, 0);
	printf("reset %ld %ld\n", (long)SendMessage(h, count, 0, 0),
	    (long)SendMessage(h, get, 0, 0));
}

static void
scroll(HWND h, int bar)
{
	SCROLLINFO i = { sizeof(i), SIF_RANGE | SIF_PAGE | SIF_POS, -5,
	    30, 6, 80, 0 };
	int old;

	printf("scroll %d %d\n", bar, SetScrollInfo(h, bar, &i, TRUE));
	old = SetScrollPos(h, bar, -99, TRUE);
	i.fMask = SIF_ALL;
	if (GetScrollInfo(h, bar, &i))
		printf("old %d range %d %d page %u pos %d track %d\n",
		    old, i.nMin, i.nMax, i.nPage, i.nPos, i.nTrackPos);
}

static void
menus(HWND h)
{
	HMENU m = LoadMenu(app, ID(101)), f = GetSubMenu(m, 0);
	WCHAR s[40];
	int n = GetMenuString(m, 0, s, 40, MF_BYPOSITION);

	printf("menu %d %d %ls %d %u\n", GetMenuItemCount(m), n, s,
	    GetMenuItemCount(f), GetMenuItemID(f, 2));
	n = GetMenuString(m, 42, s, 40, MF_BYCOMMAND);
	printf("by id %d %ls disabled %d\n", n, s,
	    !!(GetMenuState(f, 43, MF_BYCOMMAND) & MF_GRAYED));
	SetMenu(h, m);
	printf("attached %d\n", GetMenu(h) == m);
	AppendMenu(f, MF_STRING, 99, L"Other");
	CheckMenuItem(f, 99, MF_CHECKED);
	printf("append %d checked %d\n", GetMenuItemCount(f),
	    !!(GetMenuState(f, 99, MF_BYCOMMAND) & MF_CHECKED));
	DeleteMenu(f, 99, MF_BYCOMMAND);
	printf("delete %d\n", GetMenuItemCount(f));
	SetMenu(h, NULL);
	printf("destroy %d\n", DestroyMenu(m));
}

static void
icons(void)
{
	HICON icon = LoadImage(app, ID(104), IMAGE_ICON, 2, 2, 0);
	HDC dc = CreateCompatibleDC(NULL);
	HBITMAP bm = CreateBitmap(6, 6, 1, 32, NULL);
	HGDIOBJ old = SelectObject(dc, bm);

	printf("icon %d %d\n", icon != NULL,
	    DrawIconEx(dc, 1, 1, icon, 4, 4, 0, NULL, DI_NORMAL));
	printf("pixels %06lx %06lx %06lx %06lx\n", GetPixel(dc, 1, 1),
	    GetPixel(dc, 4, 1), GetPixel(dc, 1, 4), GetPixel(dc, 4, 4));
	printf("destroy icon %d\n", DestroyIcon(icon));
	icon = LoadIconA(app, MAKEINTRESOURCEA(104));
	printf("shared %d same %d\n", !!icon, LoadIcon(app, ID(104)) == icon);
	printf("draw %d\n", DrawIcon(dc, 1, 1, icon));
	printf("clipped %06lx %06lx\n", GetPixel(dc, 0, 0), GetPixel(dc, 5, 5));
	SelectObject(dc, old);
	DeleteObject(bm);
	DeleteDC(dc);
}

/* Also exercised with real pointer input by qemu-window.py --widgets. The test
 * fixes the control positions in pixels so it can target individual rows. */
static INT_PTR CALLBACK
live(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
	static int mask;
	HWND list, combo, bar;
	int n;

	switch (msg) {
	case WM_INITDIALOG:
		list = GetDlgItem(h, 201);
		combo = GetDlgItem(h, 202);
		bar = GetDlgItem(h, 203);
		SetWindowPos(h, NULL, 0, 0, 420, 300, SWP_NOMOVE | SWP_NOZORDER);
		SetMenu(h, LoadMenu(app, ID(101)));
		SetScrollRange(h, SB_VERT, 0, 50, TRUE);
		SetScrollRange(h, SB_HORZ, 0, 50, TRUE);
		SetScrollRange(bar, SB_CTL, 0, 50, TRUE);
		MoveWindow(list, 12, 36, 150, 116, TRUE);
		MoveWindow(combo, 180, 36, 150, 94, TRUE);
		MoveWindow(bar, 180, 145, 160, 17, TRUE);
		MoveWindow(GetDlgItem(h, IDOK), 240, 194, 94, 30, TRUE);
		MoveWindow(GetDlgItem(h, 204), 350, 36, 32, 32, TRUE);
		for (n = 0; n < 3; n++) {
			static const WCHAR *const fruit[] = { L"Apple", L"Lime", L"Pear" };
			SendMessage(list, LB_ADDSTRING, 0, (LPARAM)fruit[n]);
			SendMessage(combo, CB_ADDSTRING, 0, (LPARAM)fruit[n]);
		}
		return TRUE;
	case WM_HSCROLL: case WM_VSCROLL:
		if (LOWORD(wp) == SB_LINEDOWN) {
			mask |= lp ? 4 : msg == WM_VSCROLL ? 8 : 16;
			SetScrollPos(lp ? (HWND)lp : h, lp ? SB_CTL :
			    msg == WM_VSCROLL ? SB_VERT : SB_HORZ, 20, TRUE);
		}
		return TRUE;
	case WM_COMMAND:
		switch (LOWORD(wp)) {
		case 201:
			if (HIWORD(wp) == LBN_SELCHANGE &&
			    SendMessage((HWND)lp, LB_GETCURSEL, 0, 0) == 1)
				mask |= 1;
			break;
		case 202:
			if (HIWORD(wp) == CBN_SELCHANGE &&
			    SendMessage((HWND)lp, CB_GETCURSEL, 0, 0) == 1)
				mask |= 2;
			break;
		case 42: mask |= 32; break;
		case IDOK: case IDCANCEL:
			EndDialog(h, mask);
			break;
		}
		return TRUE;
	}
	return FALSE;
}

int
main(int argc, char **argv)
{
	HWND h, b;
	WCHAR s[64];

	app = GetModuleHandle(NULL);
	if (argc > 1)
		return DialogBoxParam(app, ID(102), NULL, live, 0);
	h = CreateDialogParam(app, ID(102), NULL, dialog, 19);
	if (!h)
		return 1;
	GetDlgItemText(h, 200, s, 64);
	printf("label %ls\n", s);
	printf("static icon %d\n", !!SendMessage(GetDlgItem(h, 204), STM_GETICON, 0, 0));
	choices(GetDlgItem(h, 201), 0);
	choices(GetDlgItem(h, 202), 1);
	printf("notifications %d\n", notices);
	b = GetDlgItem(h, 203);
	scroll(b, SB_CTL);
	printf("control pos %ld\n", (long)SendMessage(b, SBM_GETPOS, 0, 0));
	SendMessage(b, WM_KEYDOWN, VK_RIGHT, 1);
	SendMessage(b, WM_KEYUP, VK_RIGHT, 1);
	scroll(h, SB_VERT);
	scroll(h, SB_HORZ);
	ShowScrollBar(h, SB_BOTH, FALSE);
	printf("hidden %d\n", !(GetWindowLong(h, GWL_STYLE) &
	    (WS_HSCROLL | WS_VSCROLL)));
	menus(h);
	DestroyWindow(h);
	printf("result %ld\n", (long)DialogBoxParam(app, ID(103), NULL,
	    dialog, 33));
	icons();
	return 0;
}
