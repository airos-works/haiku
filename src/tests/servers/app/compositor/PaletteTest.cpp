/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

// Run unobscured, especially with an appearance file that only enables
// compositing. Compare app_server's drawing colors with the client palette.
#include <Application.h>
#include <Bitmap.h>
#include <Region.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>

#include <initializer_list>
#include <stdio.h>
#include <string.h>

#include "DisplayBuffer.h"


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


template<typename ReadPixel>
static bool
check_colors(ReadPixel pixel, bool report)
{
	bool ok = true;
	for (int row = 0; row < 3; row++) {
		int y = row * kSize + kSize / 2;
		for (int i = 0; i < (row == 2 ? 1 : kCount); i++) {
			uint32 seen = pixel(i * kSize + kSize / 2, y);
			rgb_color expected = ui_color(kColors[i]);
			if (row == 1)
				expected = tint_color(expected, B_DARKEN_1_TINT);
			uint32 rgb = (expected.red << 16) | (expected.green << 8) | expected.blue;
			if (seen == rgb)
				continue;
			ok = false;
			if (report) {
				printf("FAIL %s row %d: got %06" B_PRIx32 " expected %06" B_PRIx32 "\n",
					ui_color_name(kColors[i]), row, seen, rgb);
			}
		}
	}
	return ok;
}


static bool
check(BScreen& screen, BRect frame, const DisplayBuffer& display, bool report)
{
	if (display.Mapped()) {
		float scale = screen.DeviceScale();
		if (frame.right * scale >= display.Width() || frame.bottom * scale >= display.Height())
			return false;
		return check_colors([&](int x, int y) {
			return display.Pixel((frame.left + x) * scale, (frame.top + y) * scale);
		}, report);
	}

	BBitmap bitmap(frame, B_RGB32);
	if (bitmap.InitCheck() != B_OK || screen.ReadBitmap(&bitmap, false, &frame) != B_OK)
		return false;
	return check_colors([&](int x, int y) {
		const uint8* p = (const uint8*)bitmap.Bits() + y * bitmap.BytesPerRow() + 4 * x;
		return uint32((p[2] << 16) | (p[1] << 8) | p[0]);
	}, report);
}


// Tiled view backgrounds are drawn again when a workspace's windows
// return. Check the original phase through separated clips and padding.
static bool
check_tiles()
{
	const int width = 19, height = 7;
	BBitmap source(BRect(0, 0, width - 1, height - 1), 0, B_RGBA32, 96);
	BBitmap target(BRect(0, 0, 100, 62), B_BITMAP_ACCEPTS_VIEWS, B_RGBA32, 424);
	if (source.InitCheck() != B_OK || target.InitCheck() != B_OK || !target.Lock())
		return false;
	BView* view = new BView(target.Bounds(), "tiles", B_FOLLOW_NONE, 0);
	target.AddChild(view);
	view->SetDrawingMode(B_OP_COPY);
	BRegion clip(BRect(3, 5, 96, 56));
	clip.Exclude(BRect(21, 18, 46, 53));
	view->ConstrainClippingRegion(&clip);
	for (int y = 0; y < height; y++) {
		uint32* row = (uint32*)((uint8*)source.Bits() + y * source.BytesPerRow());
		for (int x = 0; x < width; x++)
			row[x] = 0x51000000 + (x << 16) + (y << 8) + 193;
	}

	bool ok = true;
	BRect destination(-5, 12, 93, 60);
	for (BPoint phase : {BPoint(3, -6), BPoint(-47, 11)}) {
		memset(target.Bits(), 0x64, target.BitsLength());
		view->DrawTiledBitmap(&source, destination, phase);
		for (int y = 0; y < 63; y++) {
			const uint32* row = (const uint32*)((uint8*)target.Bits() + y * target.BytesPerRow());
			for (int x = 0; x < 101; x++) {
				uint32 expected = 0x64646464;
				if (clip.Contains(x, y) && destination.Contains(BPoint(x, y))) {
					int sx = (x - int(destination.left) + int(phase.x)) % width;
					int sy = (y - int(destination.top) + int(phase.y)) % height;
					// Solid B_OP_COPY makes the result opaque.
					expected = 0xff000000 + ((sx + width) % width << 16)
						+ ((sy + height) % height << 8) + 193;
				}
				if (row[x] != expected) {
					if (ok)
						printf("FAIL tile at %d,%d got %08x expected %08x\n", x, y,
							unsigned(row[x]), unsigned(expected));
					ok = false;
				}
			}
		}
	}
	target.Unlock();
	if (ok)
		puts("PASS tiled background, phase, clips and alpha");
	return ok;
}


int
main(int argc, char** argv)
{
	BApplication app("application/x-vnd.airOS-compositor-palette-test");
	BScreen screen;
	DisplayBuffer display;
	if (argc == 2 && !strcmp(argv[1], "--display")) {
		if (!display.Open())
			return 77;
	} else if (argc != 1) {
		fprintf(stderr, "Usage: %s [--display]\n", argv[0]);
		return 1;
	}
	if (!check_tiles())
		return 1;
	BRect frame(80, 120, 80 + kCount * kSize - 1, 120 + 3 * kSize - 1);
	BWindow* window = new BWindow(frame, "System colors", B_TITLED_WINDOW,
		B_NOT_RESIZABLE | B_NOT_CLOSABLE);
	window->AddChild(new PaletteView(window->Bounds()));
	window->Show();
	bigtime_t deadline = system_time() + 5000000;
	bool ok;
	do {
		snooze(50000);
		ok = check(screen, frame, display, false);
	} while (!ok && system_time() < deadline);
	if (!ok)
		ok = check(screen, frame, display, true);
	if (display.Mapped() && !display.Unchanged()) {
		fprintf(stderr, "Display changed during test\n");
		ok = false;
	}
	if (window->Lock())
		window->Quit();
	if (ok)
		printf("PASS %s UI colors, high, tinted low and view background\n",
			ui_dark_mode() ? "dark" : "light");
	return ok ? 0 : 1;
}
