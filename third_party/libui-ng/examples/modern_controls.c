#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "ui.h"
#include "ui_windows.h"

static uiWindow *window;
static uiWindow *secondWindow;
static uiProgressBar *progress;
static uiButton *buttons[6];
static uiLabel *label;
static int tick;
static int clicked;
static int failed;

static const uiWindowsButtonStyle blue = { RGB(29, 111, 215), RGB(255, 255, 255), RGB(22, 85, 170), 8 };
static const uiWindowsProgressBarStyle green = { RGB(225, 233, 240), RGB(18, 150, 109), RGB(178, 194, 208), 8 };

static int closing(uiWindow *w, void *data)
{
	window = NULL;
	uiQuit();
	return 1;
}

static void onClick(uiButton *button, void *data)
{
	clicked++;
	uiLabelSetText(label, "Button clicked");
}

static void reset(uiButton *button, void *data)
{
	uiWindowsWindowSetBackgroundColor(window, CLR_INVALID);
	uiWindowsLabelSetTextColor(label, CLR_INVALID);
	uiWindowsLabelSetBackgroundColor(label, CLR_INVALID);
	uiWindowsProgressBarSetStyle(progress, NULL);
	for (int i = 0; i < 6; i++) {
		uiWindowsButtonSetStyle(buttons[i], NULL);
		uiWindowsButtonSetImage(buttons[i], NULL, uiWindowsButtonImageLeft);
	}
}

static int exercise(void *data)
{
	static const int values[] = { 0, 1, 50, 100, -1, 75 };
	if (tick < 6) {
		uiProgressBarSetValue(progress, values[tick]);
		if (uiProgressBarValue(progress) != values[tick]) failed = 1;
	}
	if (tick == 0) {
		SendMessageW((HWND) uiControlHandle(uiControl(buttons[0])), BM_CLICK, 0, 0);
		if (!clicked) failed = 1;
		uiControlDisable(uiControl(buttons[1]));
		uiControlEnable(uiControl(buttons[1]));
		uiButtonSetText(buttons[2], "Unicode: \xE2\x9C\x93");
		uiImage *replacement = uiWindowsLoadImageFromFile("res/icon/ludo.png", 16, 16, NULL);
		if (replacement != NULL) {
			uiWindowsButtonSetImage(buttons[0], replacement, uiWindowsButtonImageRight);
			uiFreeImage(replacement);
		} else failed = 1;
	}
	if (tick == 6) reset(NULL, NULL);
	if (++tick < 8) return 1;
	uiControlDestroy(uiControl(window));
	window = NULL;
	if (secondWindow != NULL) uiControlDestroy(uiControl(secondWindow));
	secondWindow = NULL;
	uiQuit();
	return 0;
}

int main(int argc, char **argv)
{
	uiInitOptions options = {0};
	const char *error = uiInit(&options);
	if (error != NULL) {
		fprintf(stderr, "%s\n", error);
		uiFreeInitError(error);
		return 1;
	}
	uiImage *icon = uiWindowsLoadImageFromFile("res/icon/ludo.ico", 24, 24, NULL);
	uiImage *png = uiWindowsLoadImageFromFile("res/toolbars/32/add.png", 24, 24, NULL);
	if (icon == NULL || png == NULL) {
		fprintf(stderr, "Run the demo from the Ludo project or installed directory.\n");
		if (icon != NULL) uiFreeImage(icon);
		if (png != NULL) uiFreeImage(png);
		uiUninit();
		return 1;
	}
	HRESULT hr = S_OK;
	uiImage *missing = uiWindowsLoadImageFromFile("res/icon/nonexistent.ico", 24, 24, &hr);
	if (missing != NULL || SUCCEEDED(hr)) failed = 1;
	if (missing != NULL) uiFreeImage(missing);
	if (argc > 2) {
		uiImage *jpeg = uiWindowsLoadImageFromFile(argv[2], 24, 16, &hr);
		if (jpeg == NULL || FAILED(hr)) failed = 1;
		if (jpeg != NULL) uiFreeImage(jpeg);
	}
	if (uiWindowsLoadImageFromFile("res/icon/ludo.ico", 0, 24, &hr) != NULL || SUCCEEDED(hr)) failed = 1;
	window = uiNewWindow("Modern controls - C demo", 560, 360, 0);
	uiWindowSetMargined(window, 1);
	uiWindowOnClosing(window, closing, NULL);
	uiWindowsWindowSetBackgroundColor(window, RGB(240, 247, 252));
	uiBox *box = uiNewVerticalBox();
	uiBoxSetPadded(box, 1);
	uiWindowSetChild(window, uiControl(box));
	label = uiNewLabel("Styled controls with native keyboard navigation");
	uiWindowsLabelSetTextColor(label, RGB(18, 75, 140));
	uiWindowsLabelSetBackgroundColor(label, RGB(220, 240, 255));
	uiBoxAppend(box, uiControl(label), 0);
	const char *names[] = { "Left", "Right", "Top", "Bottom", "Icon only", "Text only" };
	uiBox *row = uiNewHorizontalBox();
	uiBoxSetPadded(row, 1);
	for (int i = 0; i < 6; i++) {
		buttons[i] = uiNewButton(names[i]);
		uiWindowsButtonSetStyle(buttons[i], &blue);
		uiWindowsButtonSetImage(buttons[i], i == 0 ? png : icon, (uiWindowsButtonImagePosition) i);
		uiButtonOnClicked(buttons[i], onClick, NULL);
		uiBoxAppend(row, uiControl(buttons[i]), 1);
	}
	uiFreeImage(icon);
	uiFreeImage(png);
	uiBoxAppend(box, uiControl(row), 0);
	progress = uiNewProgressBar();
	uiWindowsProgressBarSetStyle(progress, &green);
	uiProgressBarSetValue(progress, 65);
	uiBoxAppend(box, uiControl(progress), 0);
	uiButton *resetButton = uiNewButton("Reset to native style");
	uiButtonOnClicked(resetButton, reset, NULL);
	uiBoxAppend(box, uiControl(resetButton), 0);
	uiControlShow(uiControl(window));
	if (argc > 1 && strcmp(argv[1], "--test") == 0) {
		secondWindow = uiNewWindow("Independent background", 280, 180, 0);
		uiWindowsWindowSetBackgroundColor(secondWindow, RGB(255, 240, 210));
		uiGroup *group = uiNewGroup("Nested label");
		uiGroupSetChild(group, uiControl(uiNewLabel("Independent palette")));
		uiWindowSetChild(secondWindow, uiControl(group));
		uiControlShow(uiControl(secondWindow));
		uiTimer(300, exercise, NULL);
	}
	uiMain();
	if (window != NULL) uiControlDestroy(uiControl(window));
	if (secondWindow != NULL) uiControlDestroy(uiControl(secondWindow));
	uiUninit();
	if (argc > 1) printf("Modern controls: %s\n", failed ? "FAIL" : "PASS");
	return failed;
}
