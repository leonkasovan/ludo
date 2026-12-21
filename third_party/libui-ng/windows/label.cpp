// 11 april 2015
#include "uipriv_windows.hpp"

struct uiLabel {
	uiWindowsControl c;
	HWND hwnd;
	COLORREF textColor;
	HBRUSH backgroundBrush;
};

static const WCHAR labelProperty[] = L"libui.LabelColors";

static void uiLabelDestroy(uiControl *c)
{
	uiLabel *l = uiLabel(c);
	RemovePropW(l->hwnd, labelProperty);
	uiWindowsEnsureDestroyWindow(l->hwnd);
	if (l->backgroundBrush != NULL) DeleteObject(l->backgroundBrush);
	uiFreeControl(c);
}

uiWindowsControlAllDefaultsExceptDestroy(uiLabel)

BOOL uiprivLabelColors(HWND parent, HWND child, HDC dc, LRESULT *result)
{
	uiLabel *l = (uiLabel *) GetPropW(child, labelProperty);
	if (l == NULL || uiprivHighContrast()) return FALSE;
	HBRUSH brush = l->backgroundBrush;
	if (brush == NULL) brush = uiprivWindowBackgroundBrush(parent);
	if (brush == NULL && l->textColor == CLR_INVALID) return FALSE;
	if (brush == NULL) {
		brush = (HBRUSH) SendMessageW(parent, WM_CTLCOLORSTATIC, (WPARAM) dc, (LPARAM) parent);
		if (brush == NULL) brush = GetSysColorBrush(COLOR_BTNFACE);
	}
	SetBkMode(dc, TRANSPARENT);
	SetTextColor(dc, !IsWindowEnabled(child) ? GetSysColor(COLOR_GRAYTEXT) :
		(l->textColor == CLR_INVALID ? GetSysColor(COLOR_WINDOWTEXT) : l->textColor));
	*result = (LRESULT) brush;
	return TRUE;
}

void uiWindowsLabelSetTextColor(uiLabel *l, COLORREF color)
{
	l->textColor = color;
	invalidateRect(l->hwnd, NULL, TRUE);
}

void uiWindowsLabelSetBackgroundColor(uiLabel *l, COLORREF color)
{
	HBRUSH brush = color != CLR_INVALID ? CreateSolidBrush(color) : NULL;
	if (color != CLR_INVALID && brush == NULL) return;
	if (l->backgroundBrush != NULL) DeleteObject(l->backgroundBrush);
	l->backgroundBrush = brush;
	invalidateRect(l->hwnd, NULL, TRUE);
}

static void uiLabelMinimumSize(uiWindowsControl *c, int *width, int *height)
{
	uiLabel *l = uiLabel(c);
	uiWindowsSizing sizing;
	int y;

	*width = uiWindowsWindowTextWidth(l->hwnd);
	y = uiWindowsWindowTextHeight(l->hwnd);
	uiWindowsGetSizing(l->hwnd, &sizing);
	uiWindowsSizingDlgUnitsToPixels(&sizing, NULL, &y);
	*height = y;
}

char *uiLabelText(uiLabel *l)
{
	return uiWindowsWindowText(l->hwnd);
}

void uiLabelSetText(uiLabel *l, const char *text)
{
	uiWindowsSetWindowText(l->hwnd, text);
	// changing the text might necessitate a change in the label's size
	uiWindowsControlMinimumSizeChanged(uiWindowsControl(l));
}

uiLabel *uiNewLabel(const char *text)
{
	uiLabel *l;
	WCHAR *wtext;

	uiWindowsNewControl(uiLabel, l);

	wtext = toUTF16(text);
	l->hwnd = uiWindowsEnsureCreateControlHWND(0,
		L"static", wtext,
		// SS_LEFTNOWORDWRAP clips text past the end; SS_NOPREFIX avoids accelerator translation
		// controls are vertically aligned to the top by default (thanks Xeek in irc.freenode.net/#winapi)
		SS_LEFTNOWORDWRAP | SS_NOPREFIX,
		hInstance, NULL,
		TRUE);
	uiprivFree(wtext);
	l->textColor = CLR_INVALID;
	SetPropW(l->hwnd, labelProperty, l);

	return l;
}
