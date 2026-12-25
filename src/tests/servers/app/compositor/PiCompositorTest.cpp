/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

// Exercise V3D in a private buffer by default. --rpi-display tests app_server
// on an unobscured desktop, including the capture mirror after direct writes.
#include <algorithm>
#include <stdio.h>
#include <string.h>
#include <vector>

#include <Application.h>
#include <Bitmap.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>

#include <AppServerLink.h>
#include <ServerProtocol.h>

#include "GLESChecks.h"
#include "PiDisplay.h"


#define CHECK(condition) do { if (!(condition)) { \
	fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); return 1; \
} } while (0)


static uint32
pixel(BBitmap* bitmap, int x, int y)
{
	// Coordinates are relative to Bits(), even for a cropped screen bitmap.
	if (!bitmap || x < 0 || y < 0 || x > bitmap->Bounds().IntegerWidth()
		|| y > bitmap->Bounds().IntegerHeight())
		return 0;
	const uint8* row = (const uint8*)bitmap->Bits() + y * bitmap->BytesPerRow();
	return ((const uint32*)row)[x] & 0xffffff;
}


static int
check_display(BWindow* window, PiDisplay& display, BScreen& screen)
{
	float scale = screen.DeviceScale();
	const uint32 mixed = 0x59396c;
	const uint32 bare = 0x332dc1;

	// Observe both the covered and the newly exposed pixels before any
	// screenshot can force a synchronous redraw.
	std::vector<bigtime_t> times;
	for (int i = 0; i < 42; i++) {
		bigtime_t start = system_time();
		int left = (i & 1) ? 150 : 350;
		CHECK(window->Lock());
		window->MoveTo(left, 190);
		window->Sync();
		window->Unlock();
		int covered = left == 150 ? 200 : 675;
		int exposed = left == 150 ? 675 : 200;
		bigtime_t deadline = system_time() + 650000;
		while (display.Pixel(covered * scale, 300 * scale) != mixed
			|| display.Pixel(exposed * scale, 300 * scale) != bare) {
			CHECK(system_time() < deadline);
			snooze(300);
		}
		if (i >= 2)
			times.push_back(system_time() - start);
		snooze(8000);
	}
	CHECK(display.Unchanged());
	std::sort(times.begin(), times.end());
	printf("Translucent move: 40 samples, median %.2f ms, p95 %.2f ms, max %.2f ms\n",
		times[20] / 1000.0, times[37] / 1000.0, times.back() / 1000.0);
	{
		BPrivate::AppServerLink link;
		link.StartMessage(AS_IS_VULKAN_COMPOSITOR_ACTIVE);
		int32 status;
		CHECK(link.FlushWithReply(status) == B_OK && status == B_OK);
		bool gpu = false, direct = false, gles = false;
		link.Read<bool>(&gpu);
		link.Read<bool>(&direct);
		link.Read<bool>(&gles);
		CHECK(gpu && direct && gles);
	}

	BBitmap native(BRect(0, 0, display.Width() - 1, display.Height() - 1), B_RGB32);
	CHECK(screen.ReadDeviceBitmap(&native) == B_OK);
	CHECK(pixel(&native, 200 * scale, 300 * scale) == mixed);
	CHECK(pixel(&native, 675 * scale, 300 * scale) == bare);
	BBitmap* logical = NULL;
	BRect rect(195, 295, 680, 305);
	CHECK(screen.GetBitmap(&logical, false, &rect) == B_OK);
	bool matches = pixel(logical, 5, 5) == mixed && pixel(logical, 480, 5) == bare;
	delete logical;
	CHECK(matches && display.Unchanged());
	puts("PASS direct V3D display, 40 translucent moves and both capture scales");
	return 0;
}


static int
live_test()
{
	BApplication application("application/x-vnd.airOS-GLESCompositorTest");
	BScreen screen;
	PiDisplay display;
	CHECK(is_composited_desktop() && display.Open());
	CHECK(screen.Frame().Contains(BRect(0, 0, 900, 700)));
	CHECK(675 * screen.DeviceScale() < display.Width());
	CHECK(300 * screen.DeviceScale() < display.Height());

	// On a 200% 4K desktop the backing store exceeds the upload
	// budget, but the strip sampled during a move still fits.
	int right = screen.Frame().right >= 1050 ? 1000 : 870;
	BWindow* bottom = new BWindow(BRect(45, 70, right, 670), "Pi presentation",
		B_TITLED_WINDOW, B_NOT_CLOSABLE);
	BView* back = new BView(bottom->Bounds(), "background", 0, 0);
	back->SetViewColor(51, 45, 193);
	bottom->AddChild(back);
	bottom->Show();
	BWindow* top = new BWindow(BRect(150, 190, 550, 490), "GLES test",
		B_TITLED_WINDOW, B_NOT_CLOSABLE | B_TRANSPARENT_WINDOW);
	BView* overlay = new BView(top->Bounds(), "overlay", 0, 0);
	overlay->SetViewColor(127, 69, 23, 128);
	top->AddChild(overlay);
	top->Show();
	snooze(1200000);
	int result = check_display(top, display, screen);
	if (top->Lock())
		top->Quit();
	if (bottom->Lock())
		bottom->Quit();
	return result;
}


int
main(int argc, char** argv)
{
	if (argc == 2 && strcmp(argv[1], "--rpi-display") == 0)
		return live_test();
	bool buffered = argc == 2 && strcmp(argv[1], "--buffered") == 0;
	if (argc != 1 && !buffered) {
		fprintf(stderr, "Usage: pi_compositor_test [--rpi-display | --buffered]\n");
		return 2;
	}
	return test_gles(buffered);
}
