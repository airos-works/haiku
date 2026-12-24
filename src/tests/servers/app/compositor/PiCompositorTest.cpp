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

#include "PiCompositor.h"
#include "PiDisplay.h"


#define CHECK(condition) do { if (!(condition)) { \
	fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); return 1; \
} } while (0)


static uint32
blend(uint32 pixel, uint32 under, uint32 alpha, bool round = true)
{
	uint32 result = 0xff000000;
	for (int shift = 0; shift < 24; shift += 8) {
		unsigned a = (pixel >> shift) & 255;
		unsigned b = (under >> shift) & 255;
		result |= ((a * alpha + b * (255 - alpha) + (round ? 127 : 0)) / 255) << shift;
	}
	return result;
}


static int
check(PiCompositor& gpu, uint32* output, int pitch)
{
	const int width = 320, height = 192;
	uint32 pixels[128 * 84];
	BRect frame(39, 22, 159, 105);
	BRegion layer(frame);
	BRegion all(BRect(0, 0, width - 1, height - 1));
	uint8 profile[31], mask[16];
	memset(profile, 255, sizeof(profile));
	for (unsigned i = 0; i < 16; i++)
		mask[i] = i * 17;
	for (unsigned i = 0; i < 128 * 84; i++)
		pixels[i] = i * 0x31251975u;
	for (int pass = 0; pass < 5; pass++) {
		BRect edit(5, 6, 7, 6);
		if (pass == 1)
			pixels[6 * 128 + 5] = 0x9d792566;
		BRegion damage(all);
		if (pass == 1)
			damage.Set(edit.OffsetByCopy(frame.LeftTop()));
		else if (pass == 2)
			damage.Exclude(BRect(85, 24, 95, 55));
		memset(output, 0x5a, pitch * height * 4);
		CHECK(gpu.Begin(width, height, 1));
		CHECK(gpu.Fill(all, {37, 83, 171, 255}));
		CHECK(gpu.Surface(1, frame, pixels, 128 * 4, pass ? 2 : 1, 1, edit));
		if (pass == 4)
			CHECK(gpu.Window(layer, 255));
		else
			CHECK(gpu.Window(layer, 193, pass > 1));
		BRect shadow(160, 110, 240, 166);
		CHECK(gpu.Shadow(BRegion(shadow), profile, &shadow, 1, 68, {}, false));
		BRect corner(39, 22, 42, 25);
		if (pass < 4)
			CHECK(gpu.Corner(BRegion(corner), 255, corner, pass, mask));
		CHECK(gpu.Finish());
		CHECK(!gpu.Present(damage, 2, pitch * 4, output));
		CHECK(gpu.Present(damage, 1, pitch * 4, output));
		for (int y = 0; y < height; y++) {
			for (int x = 0; x < pitch; x++) {
				uint32 expected = 0x5a5a5a5a;
				if (damage.Contains(x, y)) {
					expected = 0xff2553ab;
					if (frame.Contains(BPoint(x, y))) {
						uint32 p = pixels[(y - 22) * 128 + (x - 39)];
						uint32 alpha = pass > 1 ? 193 * (p >> 24) / 255 : 193;
						expected = pass == 4 ? p : blend(p, expected, alpha);
						if (pass < 4 && corner.Contains(BPoint(x, y))) {
							int u = (pass & 1) ? 42 - x : x - 39;
							int v = (pass & 2) ? 25 - y : y - 22;
							expected = blend(p, expected, mask[v * 4 + u]);
						}
					}
					if (shadow.Contains(BPoint(x, y)))
						expected = blend(0, expected, 68, false);
				}
				if (expected != output[y * pitch + x]) {
					fprintf(stderr, "Pass %d, %d,%d: expected %08x, saw %08x\n",
						pass, x, y, expected, output[y * pitch + x]);
					return 1;
				}
			}
		}
	}
	// Move a same-sized crop across a padded source without changing
	// its key. Revision zero must refresh even the second crop.
	for (int x : {3, 57}) {
		BRect crop(39 + x, 32, 39 + x + 47, 71);
		BRegion region(crop);
		CHECK(gpu.Begin(width, height, 1));
		CHECK(gpu.Surface(1, crop, pixels + 10 * 128 + x, 128 * 4, 0, 0, BRect()));
		CHECK(gpu.Window(region, 255));
		CHECK(gpu.Finish());
		CHECK(gpu.Present(region, 1, pitch * 4, output));
		for (int y = 0; y < 40; y++) {
			CHECK(memcmp(output + (32 + y) * pitch + 39 + x,
				pixels + (10 + y) * 128 + x, 48 * 4) == 0);
		}
	}
	// Keep the same area through a move, a partial reveal, an edit
	// outside the cached crop, a one-pixel update and an origin change.
	const uint32 expectedBytes[] = {48 * 40 * 4, 0, 0, 0, 4, 48 * 40 * 4};
	for (int pass = 0; pass < 6; pass++) {
		BRect crop(3, 10, 50, 49);
		if (pass == 2)
			crop.InsetBy(8, 8);
		if (pass == 5)
			crop.OffsetBy(54, 0);
		BRect view = frame.OffsetByCopy(pass * 7, pass * 2);
		BRect dest = crop.OffsetByCopy(view.LeftTop());
		BRegion region(dest);
		uint64 revision = pass < 3 ? 4 : pass == 3 ? 5 : 6;
		int editX = pass == 3 ? 70 : 30;
		BRect edit(editX, 20, editX, 20);
		if (pass == 3 || pass == 4)
			pixels[20 * 128 + editX] ^= 0x35aa99;
		CHECK(gpu.Begin(width, height, 1));
		CHECK(gpu.Surface(2, view, pixels, 128 * 4, revision, revision - 1, edit, crop));
		CHECK(gpu.Uploaded() == expectedBytes[pass]);
		CHECK(gpu.Window(region, 255));
		CHECK(gpu.Finish());
		CHECK(gpu.Present(region, 1, pitch * 4, output));
		for (int y = 0; y <= crop.IntegerHeight(); y++) {
			CHECK(memcmp(output + (int(dest.top) + y) * pitch + int(dest.left),
				pixels + (int(crop.top) + y) * 128 + int(crop.left),
				(crop.IntegerWidth() + 1) * 4) == 0);
		}
	}
	gpu.Trim();
	printf("PASS resident crop, zero-byte move and four-byte edit at pitch %d\n", pitch * 4);
	printf("PASS pitch %d, layers, cached edits, masks, shadows, clipping and guards\n",
		pitch * 4);
	return 0;
}


// At 200% these are the backing sizes of the wide and tall resize
// cases. Exercise the 4K crops even when no HDMI display is connected.
static int
check_resize(PiCompositor& gpu, uint32* output)
{
	const int width = 3840, height = 2160;
	BRect screen(0, 0, width - 1, height - 1);
	std::vector<uint32> pixels(6144 * 512);
	for (int pass = 0; pass < 12; pass++) {
		bool tall = pass % 2 != 0;
		int pitch = tall ? 512 : 6144;
		BRect frame(80, 80, 80 + pitch - 1, 80 + (tall ? 6144 : 512) - 1);
		BRect visible = frame & screen;
		BRect crop = visible.OffsetToCopy(0, 0);
		BRegion damage(visible);
		// Alternate a resize and an in-place repaint of the same crop.
		for (int step = 0; step < 2; step++) {
			uint32 color = step == 0 ? 0xffe31f2a : 0xff2a1fe3;
			std::fill(pixels.begin(), pixels.end(), color);
			uint64 revision = 10 + pass * 2 + step;
			CHECK(gpu.Begin(width, height, 2));
			CHECK(gpu.Surface(5, frame, pixels.data(), pitch * 4, revision,
				step ? revision - 1 : 0, frame.OffsetToCopy(0, 0), crop));
			CHECK(gpu.Window(damage, 255));
			CHECK(gpu.Finish());
			CHECK(gpu.Present(damage, 2, width * 4, output));
			for (int y = 80; y <= visible.bottom; y++) {
				CHECK(memcmp(output + y * width + 80, pixels.data(),
					(crop.IntegerWidth() + 1) * 4) == 0);
			}
		}
	}
	puts("PASS 4K wide and tall crops, including in-place repaints");
	return 0;
}


// Sweep every input byte and pixel alpha over the light and dark panel
// colors. Rounding a normalized mix on V3D can miss by one channel level.
static int
check_ramp(PiCompositor& gpu, uint32* output)
{
	const int size = 256;
	BRect frame(0, 0, size - 1, size - 1);
	BRegion all(frame);
	std::vector<uint32> pixels(size * size);
	for (uint32 a = 0; a < size; a++) {
		for (uint32 x = 0; x < size; x++)
			pixels[a * size + x] = (a << 24) | (x << 16) | ((255 - x) << 8) | (x ^ a);
	}

	for (uint8 gray : {216, 53}) {
		for (uint8 opacity : {255, 193}) {
			CHECK(gpu.Begin(size, size, 1));
			CHECK(gpu.Fill(all, {gray, gray, gray, 255}));
			CHECK(gpu.Surface(2, frame, pixels.data(), size * 4, 1, 0, BRect()));
			CHECK(gpu.Window(all, opacity, true));
			CHECK(gpu.Finish());
			CHECK(gpu.Present(all, 1, size * 4, output));
			for (int i = 0; i < size * size; i++) {
				uint32 alpha = (pixels[i] >> 24) * opacity / 255;
				uint32 expected = blend(pixels[i], gray * 0x010101, alpha);
				if (output[i] != expected) {
					fprintf(stderr, "Panel %u opacity %u pixel %08x: expected %08x, saw %08x\n",
						gray, opacity, pixels[i], expected, output[i]);
					return 1;
				}
			}
		}
	}
	gpu.Trim();
	puts("PASS light and dark panel ramps, 262144 pixels");
	return 0;
}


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
	BApplication application("application/x-vnd.airOS-PiCompositorTest");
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
	if (argc != 1) {
		fprintf(stderr, "Usage: pi_compositor_test [--rpi-display]\n");
		return 2;
	}
	void* bits;
	area_id area = create_area("Pi compositor test", &bits, B_ANY_ADDRESS,
		3840 * 2160 * 4, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
	CHECK(area >= 0);
	{
		PiCompositor gpu;
		if (!gpu.Init()) {
			fprintf(stderr, "No V3D compositor\n");
			return 77;
		}
		CHECK(check(gpu, (uint32*)bits, 333) == 0);
		CHECK(check(gpu, (uint32*)bits, 512) == 0);
		CHECK(check_ramp(gpu, (uint32*)bits) == 0);
		CHECK(check_resize(gpu, (uint32*)bits) == 0);
	}
	delete_area(area);
	return 0;
}
