#define _WIN32_WINNT 0x0601
#define UNICODE
#include <windows.h>
#include <commctrl.h>
#include <shlobj.h>
#include <ntsecapi.h>
#include <stdio.h>
#include <string.h>

static int checks, bad, notifications;
#define CHECK(x) do { checks++; if (!(x)) { bad++; \
	printf("line %d: %s\n", __LINE__, #x); } } while (0)

static LRESULT CALLBACK
parent(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
	if (msg == WM_NOTIFY && ((NMHDR *)lp)->code == TVN_SELCHANGEDW)
		notifications++;
	return DefWindowProcW(h, msg, wp, lp);
}

static void
views(HWND h)
{
	HWND tree = CreateWindowW(WC_TREEVIEW, L"", WS_CHILD | TVS_HASBUTTONS,
	    0, 0, 150, 170, h, (HMENU)42, NULL, NULL);
	TVINSERTSTRUCTW t = { .hParent = TVI_ROOT, .hInsertAfter = TVI_LAST };
	HTREEITEM root, sub;
	HWND list, header;
	WCHAR text[32];
	LVCOLUMNW c = { .mask = LVCF_TEXT | LVCF_WIDTH, .pszText = L"Name", .cx = 96 };
	LVITEMW a = { .mask = LVIF_TEXT | LVIF_PARAM, .pszText = L"entry", .lParam = 42 };

	CHECK(tree != NULL);
	t.item.mask = TVIF_TEXT | TVIF_PARAM;
	t.item.pszText = L"Session";
	t.item.lParam = 17;
	root = TreeView_InsertItem(tree, &t);
	t.hParent = root;
	t.item.pszText = L"Logging";
	sub = TreeView_InsertItem(tree, &t);
	CHECK(root && sub && TreeView_GetCount(tree) == 2);
	CHECK(TreeView_GetChild(tree, root) == sub && TreeView_GetParent(tree, sub) == root);
	CHECK(TreeView_Expand(tree, root, TVE_EXPAND));
	CHECK(TreeView_SelectItem(tree, root));
	CHECK(TreeView_SelectItem(tree, sub));
	CHECK(TreeView_GetSelection(tree) == sub && notifications == 2);
	t.item.hItem = sub;
	t.item.pszText = text;
	t.item.cchTextMax = 32;
	CHECK(TreeView_GetItem(tree, &t.item) && !lstrcmpW(text, L"Logging") && t.item.lParam == 17);
	CHECK(TreeView_DeleteItem(tree, root) && TreeView_GetCount(tree) == 0);
	list = CreateWindowW(WC_LISTVIEW, L"", WS_CHILD | LVS_REPORT, 0, 0, 250, 120,
	    h, (HMENU)43, NULL, NULL);
	CHECK(list && ListView_InsertColumn(list, 0, &c) == 0);
	header = ListView_GetHeader(list);
	CHECK(header != NULL);
	CHECK(Header_GetItemCount(header) == 1 && ListView_GetColumnWidth(list, 0) == 96);
	CHECK(ListView_InsertItem(list, &a) == 0 && ListView_GetItemCount(list) == 1);
	ListView_GetItemText(list, 0, 0, text, 32);
	CHECK(!lstrcmpW(text, L"entry"));
	ListView_SetItemState(list, 0, LVIS_SELECTED, LVIS_SELECTED);
	CHECK(ListView_GetSelectedCount(list) == 1);
	CHECK(ListView_DeleteAllItems(list) && !ListView_GetItemCount(list));
}

static void
images(void)
{
	HIMAGELIST l = ImageList_Create(16, 16, ILC_COLOR32 | ILC_MASK, 2, 1);
	HBITMAP a = CreateBitmap(32, 16, 1, 32, NULL);
	HBITMAP b = CreateBitmap(16, 16, 1, 32, NULL);
	HDC dc = CreateCompatibleDC(NULL);
	IMAGEINFO info;

	CHECK(l && a && b && dc);
	CHECK(ImageList_Add(l, a, NULL) == 0 && ImageList_GetImageCount(l) == 2);
	CHECK(ImageList_AddMasked(l, b, 0) == 2);
	CHECK(ImageList_Replace(l, 0, b, NULL));
	CHECK(ImageList_ReplaceIcon(l, 1, LoadIcon(NULL, IDI_APPLICATION)) == 1);
	CHECK(ImageList_GetImageInfo(l, 0, &info) && info.hbmImage &&
	    info.rcImage.right - info.rcImage.left == 16);
	CHECK(ImageList_SetBkColor(l, RGB(1, 2, 3)) == CLR_NONE);
	SelectObject(dc, b);
	CHECK(ImageList_Draw(l, 1, dc, 0, 0, ILD_NORMAL));
	DeleteDC(dc);
	CHECK(ImageList_Remove(l, 1) && ImageList_GetImageCount(l) == 2);
	CHECK(ImageList_SetIconSize(l, 8, 8) && !ImageList_GetImageCount(l));
	CHECK(ImageList_Destroy(l));
	DeleteObject(a);
	DeleteObject(b);
}

static void
menus(void)
{
	HMENU h = CreateMenu(), sub = CreatePopupMenu();
	WCHAR buf[32];
	MENUITEMINFOW m = { .cbSize = sizeof(m), .fMask = MIIM_ID | MIIM_STRING |
	    MIIM_DATA, .wID = 9, .dwTypeData = L"nine", .dwItemData = 21 };

	CHECK(InsertMenuItemW(h, 0, TRUE, &m));
	m.dwTypeData = buf;
	m.cch = 32;
	CHECK(GetMenuItemInfoW(h, 9, FALSE, &m) && !lstrcmpW(buf, L"nine") &&
	    m.dwItemData == 21 && m.cch == 4);
	m.fMask = MIIM_STATE;
	m.fState = MFS_CHECKED;
	CHECK(SetMenuItemInfoW(h, 9, FALSE, &m) && (GetMenuState(h, 9, 0) & MF_CHECKED));
	CHECK(ModifyMenuW(h, 9, 0, 10, L"Ten") && GetMenuItemID(h, 0) == 10);
	CHECK(InsertMenuW(h, 0, MF_BYPOSITION | MF_POPUP, (UINT_PTR)sub, L"Menu"));
	CHECK(RemoveMenu(h, 0, MF_BYPOSITION) && DestroyMenu(sub));
	DestroyMenu(h);
}

static void
bars(HWND h)
{
	HWND bar, list, combo;
	TBBUTTON buttons[] = { { I_IMAGENONE, 17, TBSTATE_ENABLED, BTNS_BUTTON } };
	WCHAR s[20];
	int indices[2];

	bar = CreateToolbarEx(h, WS_CHILD, 55, 0, NULL, 0, buttons, 1, 24, 24,
	    16, 16, sizeof(TBBUTTON));
	CHECK(bar && SendMessage(bar, TB_BUTTONCOUNT, 0, 0) == 1);
	CHECK(SendMessage(bar, TB_ISBUTTONENABLED, 17, 0));
	SendMessage(bar, TB_ENABLEBUTTON, 17, FALSE);
	CHECK(!SendMessage(bar, TB_ISBUTTONENABLED, 17, 0));
	CHECK(CreateStatusWindowW(WS_CHILD, L"ready", h, 60) != NULL);
	combo = CreateWindowW(WC_COMBOBOXEXW, L"", WS_CHILD | CBS_DROPDOWN,
	    0, 0, 120, 100, h, NULL, NULL, NULL);
	CHECK(combo && SendMessage(combo, CBEM_GETEDITCONTROL, 0, 0));
	SetWindowTextW(combo, L"text");
	CHECK(GetWindowTextW(combo, s, 20) == 4 && !lstrcmpW(s, L"text"));
	list = CreateWindowW(L"ListBox", L"", WS_CHILD | LBS_MULTIPLESEL,
	    0, 0, 120, 100, h, NULL, NULL, NULL);
	SendMessage(list, LB_ADDSTRING, 0, (LPARAM)L"One");
	SendMessage(list, LB_ADDSTRING, 0, (LPARAM)L"Two");
	SendMessage(list, LB_SETSEL, TRUE, -1);
	CHECK(SendMessage(list, LB_GETSELCOUNT, 0, 0) == 2);
	CHECK(SendMessage(list, LB_GETSELITEMS, 2, (LPARAM)indices) == 2 &&
	    indices[0] == 0 && indices[1] == 1);
}

static void
shell(void)
{
	WCHAR path[MAX_PATH];
	LPITEMIDLIST id = NULL;
	SHFILEINFOW info;

	CHECK(SUCCEEDED(SHGetSpecialFolderLocation(NULL, CSIDL_PROFILE, &id)));
	CHECK(id && SHGetPathFromIDListW(id, path) && *path);
	CoTaskMemFree(id);
	CHECK(SHGetFileInfoW(L"C:\\file.txt", FILE_ATTRIBUTE_NORMAL, &info,
	    sizeof(info), SHGFI_DISPLAYNAME | SHGFI_USEFILEATTRIBUTES) &&
	    !lstrcmpW(info.szDisplayName, L"file.txt"));
}

int
main(void)
{
	WNDCLASSW c = { .lpfnWndProc = parent, .lpszClassName = L"Controls" };
	HWND h;

	InitCommonControls();
	CHECK(RegisterClassW(&c));
	h = CreateWindowW(c.lpszClassName, L"", 0, 0, 0, 400, 240,
	    NULL, NULL, NULL, NULL);
	CHECK(h);
	views(h);
	images();
	menus();
	bars(h);
	shell();
	DestroyWindow(h);
	printf("%d checks, %d failed\n", checks, bad);
	return bad != 0;
}
