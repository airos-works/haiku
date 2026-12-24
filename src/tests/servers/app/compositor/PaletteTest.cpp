/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

// Run unobscured, especially with an appearance file that only enables
// compositing. Compare app_server's drawing colors with the client palette.
#include <Application.h>
#include <Bitmap.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>

#include <stdio.h>


static const color_which kColors[] = {
	B_PANEL_BACKGROUND_COLOR, B_PANEL_TEXT_COLOR, B_MENU_BACKGROUND_COLOR,
	B_WINDOW_TAB_COLOR, B_WINDOW_TEXT_COLOR, B_WINDOW_INACTIVE_TAB_COLOR,
	B_WINDOW_INACTIVE_TEXT_COLOR, B_WINDOW_BORDER_COLOR, B_CONTROL_MARK_COLOR
};
static const int kCount = B_COUNT_OF(kColors);
static const int kSize = 32;


class PaletteView : public BView {
public:
	PaletteView(BRect frame)
		:
		BView(frame, "palette", B_FOLLOW_NONE, B_WILL_DRAW)
	{
		SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	}

	void Draw(BRect) override
	{
		for (int i = 0; i < kCount; i++) {
			BRect box(i * kSize, 0, (i + 1) * kSize - 1, kSize - 1);
			SetHighUIColor(kColors[i]);
			FillRect(box);
			SetLowUIColor(kColors[i], B_DARKEN_1_TINT);
			FillRect(box.OffsetByCopy(0, kSize), B_SOLID_LOW);
		}
	}
};


static bool
check(BScreen& screen, BRect frame, bool report)
{
	BBitmap bitmap(frame, B_RGB32);
	if (bitmap.InitCheck() != B_OK || screen.ReadBitmap(&bitmap, false, &frame) != B_OK)
		return false;

	bool ok = true;
	for (int row = 0; row < 3; row++) {
		int y = row * kSize + kSize / 2;
		const uint8* pixels = (const uint8*)bitmap.Bits() + y * bitmap.BytesPerRow();
		for (int i = 0; i < (row == 2 ? 1 : kCount); i++) {
			const uint8* p = pixels + 4 * (i * kSize + kSize / 2);
			rgb_color expected = ui_color(kColors[i]);
			if (row == 1)
				expected = tint_color(expected, B_DARKEN_1_TINT);
			if (p[2] == expected.red && p[1] == expected.green && p[0] == expected.blue)
				continue;
			ok = false;
			if (report) {
				printf("FAIL %s row %d: got %02x%02x%02x expected %02x%02x%02x\n",
					ui_color_name(kColors[i]), row, p[2], p[1], p[0],
					expected.red, expected.green, expected.blue);
			}
		}
	}
	return ok;
}


int
main()
{
	BApplication app("application/x-vnd.airOS-compositor-palette-test");
	BScreen screen;
	BRect frame(80, 120, 80 + kCount * kSize - 1, 120 + 3 * kSize - 1);
	BWindow* window = new BWindow(frame, "System colors", B_TITLED_WINDOW,
		B_NOT_RESIZABLE | B_NOT_CLOSABLE);
	window->AddChild(new PaletteView(window->Bounds()));
	window->Show();
	bigtime_t deadline = system_time() + 5000000;
	bool ok;
	do {
		snooze(50000);
		ok = check(screen, frame, false);
	} while (!ok && system_time() < deadline);
	if (!ok)
		ok = check(screen, frame, true);
	if (window->Lock())
		window->Quit();
	if (ok)
		printf("PASS %s UI colors, high, tinted low and view background\n",
			ui_dark_mode() ? "dark" : "light");
	return ok ? 0 : 1;
}
