/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

// Run on one unobscured display with Deskbar visible. Keep the pointer off
// the test window and Deskbar, especially when using a software cursor.
#include <Application.h>
#include <Bitmap.h>
#include <Deskbar.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>

#include "DisplayBuffer.h"


struct Patch {
	const char* name;
	BRect frame;
	color_which color;
	std::vector<uint32> before;

	bool Snapshot(DisplayBuffer& display, float scale)
	{
		frame = BRect(floorf(frame.left * scale), floorf(frame.top * scale),
			ceilf((frame.right + 1) * scale) - 1, ceilf((frame.bottom + 1) * scale) - 1)
			& BRect(0, 0, display.Width() - 1, display.Height() - 1);
		if (!frame.IsValid())
			return false;
		for (int32 y = frame.top; y <= frame.bottom; y++) {
			for (int32 x = frame.left; x <= frame.right; x++)
				before.push_back(display.Pixel(x, y));
		}
		return true;
	}

	bool Compare(DisplayBuffer& display, BBitmap& capture, bool stock) const
	{
		rgb_color ui = ui_color(color);
		uint32 expected = ui.red << 16 | ui.green << 8 | ui.blue;
		size_t stable = 0, errors = 0, solid = 0, index = 0;
		bool varied = false;
		uint32 first = 0;
		for (int32 y = frame.top; y <= frame.bottom; y++) {
			const uint32* row = (const uint32*)((const uint8*)capture.Bits()
				+ y * capture.BytesPerRow());
			for (int32 x = frame.left; x <= frame.right; x++) {
				// The clock, replicants or a new notification may have
				// changed during the synchronous readback.
				uint32 pixel = before[index++];
				if (pixel != display.Pixel(x, y))
					continue;
				if (stable++ == 0)
					first = pixel;
				varied |= pixel != first;
				solid += pixel == expected;
				uint32 captured = row[x] & 0xffffff;
				if (pixel != captured && errors++ == 0) {
					printf("%s at %" B_PRId32 ",%" B_PRId32 " scanout %06x capture %06x\n",
						name, x, y, unsigned(pixel), unsigned(captured));
				}
			}
		}
		// Custom themes can use gradients throughout. The stock UI has
		// solid menu and tab pixels, even with the default gradients.
		bool ok = stable >= 64 && stable * 10 >= before.size() * 9 && errors == 0
			&& (color == B_PANEL_BACKGROUND_COLOR ? solid == stable
				: varied && (!stock || solid > 0));
		printf("%s %s, %zu/%zu stable pixels, %zu mismatches, %zu exact %06x\n",
			ok ? "PASS" : "FAIL", name, stable, before.size(), errors, solid,
			unsigned(expected));
		return ok;
	}
};


int
main(int argc, char** argv)
{
	bool stock = argc == 2 && strcmp(argv[1], "--stock") == 0;
	if (argc != 1 && !stock) {
		fprintf(stderr, "Usage: %s [--stock]\n", argv[0]);
		return 1;
	}
	BApplication app("application/x-vnd.airOS-compositor-chrome-test");
	BScreen screen;
	BDeskbar deskbar;
	DisplayBuffer display;
	if (!display.Open() || !deskbar.IsRunning() || deskbar.IsAutoHide()
		|| !screen.Frame().Contains(BRect(0, 0, 479, 359)))
		return 77;

	BWindow* window = new BWindow(BRect(105, 145, 410, 310), "Window colors",
		B_TITLED_WINDOW, B_NOT_RESIZABLE | B_NOT_CLOSABLE);
	BView* view = new BView(window->Bounds(), "panel", B_FOLLOW_ALL, 0);
	view->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	window->AddChild(view);
	window->Show();
	snooze(900000);
	if (!window->Lock())
		return 1;
	BMessage settings;
	BRect tab;
	bool valid = window->GetDecoratorSettings(&settings) == B_OK
		&& settings.FindRect("tab frame", &tab) == B_OK && tab.IsValid();
	BRect panel = window->Frame().InsetByCopy(80, 50);
	color_which title = window->IsActive() ? B_WINDOW_TAB_COLOR : B_WINDOW_INACTIVE_TAB_COLOR;
	window->Unlock();

	Patch patches[] = {
		{"Deskbar", deskbar.Frame(), B_MENU_BACKGROUND_COLOR, {}},
		{"title tab", tab, title, {}},
		{"panel", panel, B_PANEL_BACKGROUND_COLOR, {}}
	};
	valid &= patches[0].frame.Width() > 0 && patches[0].frame.Height() > 0;
	bool ok = false;
	if (valid) {
		// Record the published pixels first. Capturing flushes pending
		// drawing and can hide a broken presentation.
		BBitmap capture(BRect(0, 0, display.Width() - 1, display.Height() - 1), B_RGB32);
		float scale = screen.DeviceScale();
		ok = capture.InitCheck() == B_OK && display.Unchanged();
		for (Patch& patch : patches)
			ok = ok && patch.Snapshot(display, scale);
		// Native-scale desktops can use the older screen capture API.
		// Never compare resampled logical pixels on a scaled desktop.
		if (ok && scale == 1 && screen.Frame() == capture.Bounds())
			ok = screen.ReadBitmap(&capture, false) == B_OK;
		else if (ok)
			ok = screen.ReadDeviceBitmap(&capture) == B_OK;
		ok &= display.Unchanged();
		if (ok) {
			for (const Patch& patch : patches)
				ok &= patch.Compare(display, capture, stock);
			ok &= display.Unchanged();
		} else
			fprintf(stderr, "Could not sample a stable desktop\n");
	}
	if (window->Lock())
		window->Quit();
	if (!valid)
		return 77;
	return ok ? 0 : 1;
}
