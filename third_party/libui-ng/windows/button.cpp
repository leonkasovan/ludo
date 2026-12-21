// 7 april 2015
#include "uipriv_windows.hpp"

struct uiButton {
	uiWindowsControl c;
	HWND hwnd;
	void (*onClicked)(uiButton *, void *);
	void *onClickedData;
	bool styled;
	uiWindowsButtonStyle style;
	uiImage *image;
	uiWindowsButtonImagePosition position;
};

struct buttonLayout {
	RECT text;
	RECT image;
	int width, height;
};

static bool hasImage(uiButton *b)
{
	return b->image != NULL && b->position != uiWindowsButtonTextOnly &&
		uiprivImageFirstBitmap(b->image) != NULL;
}

static buttonLayout layoutButton(uiButton *b, HDC dc, const WCHAR *title)
{
	buttonLayout layout = {};
	int iw = 0, ih = 0, tw = 0, th = 0;
	bool image = hasImage(b);
	bool vertical = b->position == uiWindowsButtonImageTop || b->position == uiWindowsButtonImageBottom;
	if (image) uiprivImageSize(b->image, dc, &iw, &ih);
	if (*title && (!image || b->position != uiWindowsButtonImageOnly)) {
		RECT measure = {};
		DrawTextW(dc, title, -1, &measure, DT_CALCRECT | DT_SINGLELINE);
		tw = measure.right;
		th = measure.bottom;
	}
	int gap = (iw && tw) ? MulDiv(6, GetDeviceCaps(dc, LOGPIXELSX), 96) : 0;
	if (vertical) {
		layout.width = iw > tw ? iw : tw;
		layout.height = ih + gap + th;
		layout.image.left = (layout.width - iw) / 2;
		layout.text.left = (layout.width - tw) / 2;
		if (b->position == uiWindowsButtonImageTop) layout.text.top = ih + gap;
		else layout.image.top = th + gap;
	} else {
		layout.width = iw + gap + tw;
		layout.height = ih > th ? ih : th;
		layout.image.top = (layout.height - ih) / 2;
		layout.text.top = (layout.height - th) / 2;
		if (b->position == uiWindowsButtonImageRight) layout.image.left = tw + gap;
		else layout.text.left = iw + gap;
	}
	layout.image.right = layout.image.left + iw;
	layout.image.bottom = layout.image.top + ih;
	layout.text.right = layout.text.left + tw;
	layout.text.bottom = layout.text.top + th;
	return layout;
}

static COLORREF blend(COLORREF a, COLORREF b, int percent)
{
	return RGB((GetRValue(a) * (100 - percent) + GetRValue(b) * percent) / 100,
		(GetGValue(a) * (100 - percent) + GetGValue(b) * percent) / 100,
		(GetBValue(a) * (100 - percent) + GetBValue(b) * percent) / 100);
}

static BOOL onWM_NOTIFY(uiControl *c, HWND hwnd, NMHDR *header, LRESULT *result)
{
	uiButton *b = uiButton(c);
	if (header->code != NM_CUSTOMDRAW || (!b->styled && !hasImage(b))) return FALSE;
	NMCUSTOMDRAW *nm = (NMCUSTOMDRAW *) header;
	if (nm->dwDrawStage != CDDS_PREPAINT) return FALSE;
	RECT client;
	GetClientRect(b->hwnd, &client);
	if (client.right <= 0 || client.bottom <= 0) return FALSE;
	HDC dc = nm->hdc;
	int saved = SaveDC(dc);
	SelectObject(dc, hMessageFont);
	WCHAR *title = windowText(b->hwnd);
	buttonLayout layout = layoutButton(b, dc, title);
	int x = (client.right - layout.width) / 2;
	int y = (client.bottom - layout.height) / 2;
	OffsetRect(&layout.image, x, y);
	OffsetRect(&layout.text, x, y);
	bool contrast = uiprivHighContrast();
	COLORREF background = uiprivParentBackground(b->hwnd, dc);
	COLORREF fill = b->styled && !contrast ? b->style.background : GetSysColor(COLOR_BTNFACE);
	COLORREF text = b->styled && !contrast ? b->style.text : GetSysColor(COLOR_BTNTEXT);
	COLORREF border = b->styled && !contrast ? b->style.border : GetSysColor(COLOR_BTNSHADOW);
	bool disabled = !IsWindowEnabled(b->hwnd) || (nm->uItemState & CDIS_DISABLED);
	if (disabled) {
		fill = blend(fill, background, 60);
		border = blend(border, background, 60);
		text = GetSysColor(COLOR_GRAYTEXT);
	} else if (nm->uItemState & (CDIS_SELECTED | CDIS_HOT)) {
		if (contrast) {
			fill = GetSysColor(COLOR_HIGHLIGHT);
			text = GetSysColor(COLOR_HIGHLIGHTTEXT);
		} else fill = blend(fill, RGB(0, 0, 0), (nm->uItemState & CDIS_SELECTED) ? 22 : 10);
	}
	float radius = (float) ((b->styled && !contrast ? b->style.cornerRadius : 3.0) * GetDeviceCaps(dc, LOGPIXELSX) / 96.0);
	float radiusLimit = (client.right < client.bottom ? client.right : client.bottom) / 2.0f;
	if (!(radius >= 0)) radius = 0;
	if (radius > radiusLimit) radius = radiusLimit;
	ID2D1DCRenderTarget *rt = makeHDCRenderTarget(dc, &client);
	rt->SetDpi(96, 96);
	rt->BeginDraw();
	rt->Clear(uiprivD2DColor(background));
	ID2D1SolidColorBrush *brush = NULL;
	if (SUCCEEDED(rt->CreateSolidColorBrush(uiprivD2DColor(border), &brush))) {
		uiprivFillRoundedRect(rt, brush, D2D1::RectF(0, 0, (float) client.right, (float) client.bottom), radius, border);
		uiprivFillRoundedRect(rt, brush, D2D1::RectF(1, 1, (float) client.right - 1, (float) client.bottom - 1), radius - 1, fill);
		if (client.right > 6 && client.bottom > 6 &&
			(GetFocus() == b->hwnd || (nm->uItemState & CDIS_FOCUS))) {
			brush->SetColor(uiprivD2DColor(text));
			float focusRadius = radius > 3 ? radius - 3 : 0;
			rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(3, 3,
				(float) client.right - 3, (float) client.bottom - 3), focusRadius, focusRadius), brush, 1.5f);
		}
		brush->Release();
	}
	if (hasImage(b)) {
		IWICBitmap *source = uiprivImageAppropriateForDC(b->image, dc);
		ID2D1Bitmap *bitmap = NULL;
		if (source != NULL && SUCCEEDED(rt->CreateBitmapFromWicBitmap(source, &bitmap))) {
			UINT pw, ph;
			if (SUCCEEDED(source->GetSize(&pw, &ph)) && pw && ph) {
				float w = (float) (layout.image.right - layout.image.left);
				float h = (float) (layout.image.bottom - layout.image.top);
				float scale = w / pw < h / ph ? w / pw : h / ph;
				float left = layout.image.left + (w - pw * scale) / 2;
				float top = layout.image.top + (h - ph * scale) / 2;
				rt->DrawBitmap(bitmap, D2D1::RectF(left, top, left + pw * scale, top + ph * scale),
					disabled ? 0.45f : 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
			}
			bitmap->Release();
		}
	}
	HRESULT hr = rt->EndDraw();
	rt->Release();
	SetBkMode(dc, TRANSPARENT);
	SetTextColor(dc, text);
	if (layout.text.right > layout.text.left) {
		UINT flags = DT_SINGLELINE | DT_CENTER | DT_VCENTER;
		if (SendMessageW(b->hwnd, WM_QUERYUISTATE, 0, 0) & UISF_HIDEACCEL) flags |= DT_HIDEPREFIX;
		DrawTextW(dc, title, -1, &layout.text, flags);
	}
	uiprivFree(title);
	RestoreDC(dc, saved);
	if (FAILED(hr)) return FALSE;
	*result = CDRF_SKIPDEFAULT;
	return TRUE;
}

static BOOL onWM_COMMAND(uiControl *c, HWND hwnd, WORD code, LRESULT *lResult)
{
	uiButton *b = uiButton(c);

	if (code != BN_CLICKED)
		return FALSE;
	(*(b->onClicked))(b, b->onClickedData);
	*lResult = 0;
	return TRUE;
}

static LRESULT CALLBACK buttonSubProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
	UINT_PTR id, DWORD_PTR data)
{
	uiButton *b = uiButton(data);
	if (msg == WM_NCDESTROY) RemoveWindowSubclass(hwnd, buttonSubProc, id);
	if ((b->styled || hasImage(b)) && (msg == WM_SETFOCUS || msg == WM_KILLFOCUS ||
		msg == WM_ENABLE || msg == WM_UPDATEUISTATE)) {
		LRESULT result = DefSubclassProc(hwnd, msg, wParam, lParam);
		invalidateRect(hwnd, NULL, FALSE);
		return result;
	}
	return DefSubclassProc(hwnd, msg, wParam, lParam);
}

static void uiButtonDestroy(uiControl *c)
{
	uiButton *b = uiButton(c);

	uiWindowsUnregisterWM_COMMANDHandler(b->hwnd);
	uiWindowsUnregisterWM_NOTIFYHandler(b->hwnd);
	uiWindowsEnsureDestroyWindow(b->hwnd);
	if (b->image != NULL) uiFreeImage(b->image);
	uiFreeControl(uiControl(b));
}

uiWindowsControlAllDefaultsExceptDestroy(uiButton)

// from http://msdn.microsoft.com/en-us/library/windows/desktop/dn742486.aspx#sizingandspacing
#define buttonHeight 14

static void uiButtonMinimumSize(uiWindowsControl *c, int *width, int *height)
{
	uiButton *b = uiButton(c);
	SIZE size;
	uiWindowsSizing sizing;
	int y;
	if (b->styled || hasImage(b)) {
		HDC dc = GetDC(b->hwnd);
		HFONT old = (HFONT) SelectObject(dc, hMessageFont);
		WCHAR *title = windowText(b->hwnd);
		buttonLayout layout = layoutButton(b, dc, title);
		*width = layout.width + MulDiv(24, GetDeviceCaps(dc, LOGPIXELSX), 96);
		*height = layout.height + MulDiv(12, GetDeviceCaps(dc, LOGPIXELSY), 96);
		SelectObject(dc, old);
		ReleaseDC(b->hwnd, dc);
		uiprivFree(title);
		return;
	}

	// try the comctl32 version 6 way
	size.cx = 0;		// explicitly ask for ideal size
	size.cy = 0;
	if (SendMessageW(b->hwnd, BCM_GETIDEALSIZE, 0, (LPARAM) (&size)) != FALSE) {
		*width = size.cx;
		*height = size.cy;
		return;
	}

	// that didn't work; fall back to using Microsoft's metrics
	// Microsoft says to use a fixed width for all buttons; this isn't good enough
	// use the text width instead, with some edge padding
	*width = uiWindowsWindowTextWidth(b->hwnd) + (2 * GetSystemMetrics(SM_CXEDGE));
	y = buttonHeight;
	uiWindowsGetSizing(b->hwnd, &sizing);
	uiWindowsSizingDlgUnitsToPixels(&sizing, NULL, &y);
	*height = y;
}

static void defaultOnClicked(uiButton *b, void *data)
{
	// do nothing
}

char *uiButtonText(uiButton *b)
{
	return uiWindowsWindowText(b->hwnd);
}

void uiButtonSetText(uiButton *b, const char *text)
{
	uiWindowsSetWindowText(b->hwnd, text);
	// changing the text might necessitate a change in the button's size
	uiWindowsControlMinimumSizeChanged(uiWindowsControl(b));
}

void uiButtonOnClicked(uiButton *b, void (*f)(uiButton *, void *), void *data)
{
	b->onClicked = f;
	b->onClickedData = data;
}

void uiWindowsButtonSetStyle(uiButton *b, const uiWindowsButtonStyle *style)
{
	b->styled = style != NULL;
	if (style != NULL) b->style = *style;
	uiWindowsControlMinimumSizeChanged(uiWindowsControl(b));
	invalidateRect(b->hwnd, NULL, TRUE);
}

void uiWindowsButtonSetImage(uiButton *b, uiImage *image, uiWindowsButtonImagePosition position)
{
	if (position < uiWindowsButtonImageLeft || position > uiWindowsButtonTextOnly)
		uiprivUserBug("Invalid Windows button image position.");
	uiImage *copy = uiprivRetainImage(image);
	if (b->image != NULL) uiFreeImage(b->image);
	b->image = copy;
	b->position = position;
	uiWindowsControlMinimumSizeChanged(uiWindowsControl(b));
	invalidateRect(b->hwnd, NULL, TRUE);
}

uiButton *uiNewButton(const char *text)
{
	uiButton *b;
	WCHAR *wtext;

	uiWindowsNewControl(uiButton, b);

	wtext = toUTF16(text);
	b->hwnd = uiWindowsEnsureCreateControlHWND(0,
		L"button", wtext,
		BS_PUSHBUTTON | WS_TABSTOP,
		hInstance, NULL,
		TRUE);
	uiprivFree(wtext);

	uiWindowsRegisterWM_COMMANDHandler(b->hwnd, onWM_COMMAND, uiControl(b));
	uiWindowsRegisterWM_NOTIFYHandler(b->hwnd, onWM_NOTIFY, uiControl(b));
	if (!SetWindowSubclass(b->hwnd, buttonSubProc, 0, (DWORD_PTR) b))
		logLastError(L"error subclassing button");
	uiButtonOnClicked(b, defaultOnClicked, NULL);

	return b;
}
