/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

#include <stdio.h>
#include <string.h>

#include <Application.h>
#include <Bitmap.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>

#include "GLESChecks.h"
#include "GLESCompositor.h"


// Use the original ReadBitmap API so the same probe runs on ARM64
// installations predating device-resolution captures.
static bool
check_capture(GLESCompositor& gpu, BWindow* window, BView* view)
{
	BRect frame(0, 0, 511, 255);
	BBitmap image(frame, B_RGB32);
	if (image.InitCheck() != B_OK)
		return false;
	BScreen screen;
	uint32 bad = 0;
	for (int pass = 0; pass < 2; pass++) {
		if (!gpu.Begin(512, 256, 0))
			return false;
		for (int i = 0; i < 16; i++) {
			rgb_color color = {uint8(i * 15 + pass), uint8(255 - i * 12),
				uint8(i * 7 + 32), 255};
			if (!gpu.Fill(BRegion(BRect(i * 32, 0, i * 32 + 31, 255)), color))
				return false;
		}
		if (!gpu.Finish() || !gpu.Present(BRegion(frame), 0, image.BytesPerRow(), image.Bits())
			|| !window->Lock())
			return false;
		view->DrawBitmap(&image, BPoint(0, 0));
		view->Sync();
		BRect area = view->ConvertToScreen(frame);
		window->Unlock();
		snooze(350000);

		BBitmap out(frame, B_RGB32);
		if (out.InitCheck() != B_OK || screen.ReadBitmap(&out, false, &area) != B_OK)
			return false;
		for (int y = 10; y < 246; y++) {
			const uint32* row = (const uint32*)((uint8*)out.Bits() + y * out.BytesPerRow());
			for (int x = 8; x < 504; x++) {
				int i = x / 32;
				uint32 want = (i * 15 + pass) * 65536 + (255 - i * 12) * 256 + i * 7 + 32;
				if ((row[x] & 0xffffff) != want)
					bad++;
			}
		}
	}
	printf("%s buffered GLES desktop capture, %" B_PRIu32 " wrong out of %d\n",
		bad ? "FAIL" : "PASS", bad, 496 * 236 * 2);
	return bad == 0;
}


int
main(int argc, char** argv)
{
	if (argc == 1)
		return test_gles(true);
	if (argc != 2 || strcmp(argv[1], "--capture")) {
		fprintf(stderr, "Usage: %s [--capture]\n", argv[0]);
		return 2;
	}

	BApplication app("application/x-vnd.airOS-buffered-gles-test");
	GLESCompositor gpu;
	if (!gpu.Init(true))
		return 77;
	BRect frame(170, 180, 681, 435);
	BScreen screen;
	if (!screen.Frame().Contains(frame) || screen.DeviceScale() != 1)
		return 77;
	BWindow* window = new BWindow(frame, "Buffered GLES", B_TITLED_WINDOW, B_NOT_RESIZABLE);
	BView* view = new BView(window->Bounds(), "swatches", B_FOLLOW_NONE, 0);
	view->SetViewColor(B_TRANSPARENT_COLOR);
	window->AddChild(view);
	window->Show();
	snooze(800000);
	bool passed = check_capture(gpu, window, view);
	if (window->Lock())
		window->Quit();
	return passed ? 0 : 1;
}
