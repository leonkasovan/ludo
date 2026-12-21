// 19 may 2015
#include "uipriv_windows.hpp"

struct uiProgressBar {
	uiWindowsControl c;
	HWND hwnd;
	bool styled;
	uiWindowsProgressBarStyle style;
	UINT_PTR animationTimer;
};

static void stopAnimation(uiProgressBar *p)
{
	if (p->animationTimer != 0) {
		KillTimer(p->hwnd, p->animationTimer);
		p->animationTimer = 0;
	}
}

static void uiProgressBarDestroy(uiControl *c)
{
	uiProgressBar *p = uiProgressBar(c);
	stopAnimation(p);
	uiWindowsEnsureDestroyWindow(p->hwnd);
	uiFreeControl(c);
}

uiWindowsControlAllDefaultsExceptDestroy(uiProgressBar)

// via http://msdn.microsoft.com/en-us/library/windows/desktop/dn742486.aspx#sizingandspacing
#define pbarWidth 237
#define pbarHeight 8

static void uiProgressBarMinimumSize(uiWindowsControl *c, int *width, int *height)
{
	uiProgressBar *p = uiProgressBar(c);
	uiWindowsSizing sizing;
	int x, y;

	x = pbarWidth;
	y = pbarHeight;
	uiWindowsGetSizing(p->hwnd, &sizing);
	uiWindowsSizingDlgUnitsToPixels(&sizing, &x, &y);
	*width = x;
	*height = y;
}

#define indeterminate(p) ((getStyle(p->hwnd) & PBS_MARQUEE) != 0)

int uiProgressBarValue(uiProgressBar *p)
{
	if (indeterminate(p))
		return -1;
	return SendMessage(p->hwnd, PBM_GETPOS, 0, 0);
}

static void updateAnimation(uiProgressBar *p)
{
	if (p->styled && indeterminate(p) && !uiprivHighContrast()) {
		if (p->animationTimer == 0)
			p->animationTimer = SetTimer(p->hwnd, 0x4C55444F, 30, NULL);
	} else stopAnimation(p);
	invalidateRect(p->hwnd, NULL, FALSE);
}

static void paintProgress(uiProgressBar *p, HDC dc)
{
	RECT client;
	GetClientRect(p->hwnd, &client);
	if (client.right <= 0 || client.bottom <= 0) return;
	COLORREF background = uiprivParentBackground(p->hwnd, dc);
	float radius = (float) (p->style.cornerRadius * GetDeviceCaps(dc, LOGPIXELSX) / 96.0);
	float w = (float) client.right;
	float h = (float) client.bottom;
	ID2D1DCRenderTarget *rt = makeHDCRenderTarget(dc, &client);
	rt->SetDpi(96, 96);
	rt->BeginDraw();
	rt->Clear(uiprivD2DColor(background));
	ID2D1SolidColorBrush *brush = NULL;
	if (SUCCEEDED(rt->CreateSolidColorBrush(uiprivD2DColor(p->style.border), &brush))) {
		uiprivFillRoundedRect(rt, brush, D2D1::RectF(0, 0, w, h), radius, p->style.border);
		uiprivFillRoundedRect(rt, brush, D2D1::RectF(1, 1, w - 1, h - 1), radius - 1, p->style.track);
		float left = 1, right = 1;
		if (indeterminate(p)) {
			float segment = (w - 2) * 0.30f;
			float phase = (GetTickCount64() % 1500) / 1500.0f;
			left = 1 + phase * (w - 2 + segment) - segment;
			right = left + segment;
			if (left < 1) left = 1;
			if (right > w - 1) right = w - 1;
		} else right = 1 + (w - 2) * uiProgressBarValue(p) / 100.0f;
		uiprivFillRoundedRect(rt, brush, D2D1::RectF(left, 1, right, h - 1), radius - 1, p->style.fill);
		brush->Release();
	}
	rt->EndDraw();
	rt->Release();
}

static LRESULT CALLBACK progressSubProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
	UINT_PTR id, DWORD_PTR data)
{
	uiProgressBar *p = uiProgressBar(data);
	if (msg == WM_NCDESTROY) {
		stopAnimation(p);
		RemoveWindowSubclass(hwnd, progressSubProc, id);
	} else if (msg == WM_TIMER && p->animationTimer != 0 && wParam == p->animationTimer) {
		invalidateRect(hwnd, NULL, FALSE);
		return 0;
	} else if (msg == WM_SETTINGCHANGE || msg == WM_SYSCOLORCHANGE) {
		if (p->styled) updateAnimation(p);
	} else if (p->styled && !uiprivHighContrast()) {
		if (msg == WM_ERASEBKGND) return 1;
		if (msg == WM_PAINT) {
			PAINTSTRUCT ps;
			HDC dc = BeginPaint(hwnd, &ps);
			if (dc != NULL) paintProgress(p, dc);
			EndPaint(hwnd, &ps);
			return 0;
		}
		if (msg == WM_PRINTCLIENT) {
			paintProgress(p, (HDC) wParam);
			return 0;
		}
	}
	return DefSubclassProc(hwnd, msg, wParam, lParam);
}

void uiWindowsProgressBarSetStyle(uiProgressBar *p, const uiWindowsProgressBarStyle *style)
{
	p->styled = style != NULL;
	if (style != NULL) p->style = *style;
	updateAnimation(p);
	invalidateRect(p->hwnd, NULL, TRUE);
}

// unfortunately, as of Vista progress bars have a forced animation on increase
// we have to set the progress bar to value + 1 and decrease it back to value if we want an "instant" change
// see http://stackoverflow.com/questions/2217688/windows-7-aero-theme-progress-bar-bug
// it's not ideal/perfect, but it will have to do
void uiProgressBarSetValue(uiProgressBar *p, int value)
{
	if (value == -1) {
		if (!indeterminate(p)) {
			setStyle(p->hwnd, getStyle(p->hwnd) | PBS_MARQUEE);
			SendMessageW(p->hwnd, PBM_SETMARQUEE, (WPARAM) TRUE, 0);
		}
		if (p->styled) updateAnimation(p);
		return;
	}
	if (indeterminate(p)) {
		SendMessageW(p->hwnd, PBM_SETMARQUEE, (WPARAM) FALSE, 0);
		setStyle(p->hwnd, getStyle(p->hwnd) & ~PBS_MARQUEE);
	}

	if (value < 0 || value > 100)
		uiprivUserBug("Value %d is out of range for uiProgressBars.", value);

	if (value == 100) {			// because we can't 101
		SendMessageW(p->hwnd, PBM_SETRANGE32, 0, 101);
		SendMessageW(p->hwnd, PBM_SETPOS, 101, 0);
		SendMessageW(p->hwnd, PBM_SETPOS, 100, 0);
		SendMessageW(p->hwnd, PBM_SETRANGE32, 0, 100);
		if (p->styled) updateAnimation(p);
		return;
	}
	SendMessageW(p->hwnd, PBM_SETPOS, (WPARAM) (value + 1), 0);
	SendMessageW(p->hwnd, PBM_SETPOS, (WPARAM) value, 0);
	if (p->styled) updateAnimation(p);
}

uiProgressBar *uiNewProgressBar(void)
{
	uiProgressBar *p;

	uiWindowsNewControl(uiProgressBar, p);

	p->hwnd = uiWindowsEnsureCreateControlHWND(0,
		PROGRESS_CLASSW, L"",
		PBS_SMOOTH,
		hInstance, NULL,
		FALSE);
	if (!SetWindowSubclass(p->hwnd, progressSubProc, 0, (DWORD_PTR) p))
		logLastError(L"error subclassing progress bar");

	return p;
}
