/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

// Run on an unobscured workspace. Draw a WebKit-style cloned area into a
// normal window and compare the device-pixel path with Painter's row copy.
#include <Application.h>
#include <Bitmap.h>
#include <Region.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>

#include <algorithm>
#include <math.h>
#include <stdio.h>
#include <string.h>


static bigtime_t
server_cpu()
{
	static team_id server = -1;
	if (server < 0) {
		int32 cookie = 0;
		team_info team;
		while (get_next_team_info(&cookie, &team) == B_OK) {
			if (!strcmp(team.args, "/boot/system/servers/app_server")) {
				server = team.team;
				break;
			}
		}
	}
	team_usage_info usage;
	if (server < 0 || get_team_usage_info(server, B_TEAM_USAGE_SELF, &usage) != B_OK)
		return -1;
	return usage.user_time + usage.kernel_time;
}


static bool
matches(BScreen& screen, int x, int y, uint32 color)
{
	BRect point(x, y, x + 3, y + 3);
	// Sync completes the view draw. The desktop may present it later.
	bigtime_t deadline = system_time() + 250000;
	uint32 pixel;
	do {
		BBitmap* capture = NULL;
		if (screen.GetBitmap(&capture, false, &point) != B_OK || !capture)
			return false;
		pixel = *(uint32*)capture->Bits();
		delete capture;
		if ((pixel & 0xffffff) == (color & 0xffffff))
			return true;
		snooze(5000);
	} while (system_time() < deadline);
	printf("Mismatch at %d,%d: got %08x expected %08x\n", x, y,
		(unsigned)pixel, (unsigned)color);
	return false;
}


static bool
exercise(BScreen& screen, BWindow* window, BView* view, BBitmap& bitmap)
{
	uint32* bits = (uint32*)bitmap.Bits();
	const uint32 pitch = bitmap.BytesPerRow() / 4;
	const int width = bitmap.Bounds().IntegerWidth() - 15;
	const int height = bitmap.Bounds().IntegerHeight() - 7;
	BRect source(7, 3, 7 + width - 1, 3 + height - 1);
	BRect destination = view->Bounds();
	// Paint once through a single inset clip. If the copy fence fails,
	// the new window area must retain all four margins and Painter must
	// complete this very draw, even without another update from the app.
	view->SetDrawingMode(B_OP_COPY);
	view->SetHighColor(28, 80, 150);
	view->FillRect(destination);
	BRegion inner(destination.InsetByCopy(10, 10));
	view->ConstrainClippingRegion(&inner);
	std::fill_n(bits, pitch * (height + 8), 0xffce7531u);
	view->DrawBitmap(&bitmap, source, destination, B_DEVICE_PIXEL_BITMAP);
	view->Sync();
	snooze(250000);
	BRect frame = window->Frame();
	if (!matches(screen, 100, 130, 0xffce7531u)
		|| !matches(screen, int(frame.left) + 5, 130, 0xff1c5096u)
		|| !matches(screen, int(frame.right) - 5, 130, 0xff1c5096u)
		|| !matches(screen, 100, int(frame.top) + 5, 0xff1c5096u)
		|| !matches(screen, 100, int(frame.bottom) - 5, 0xff1c5096u))
		return false;
	view->ConstrainClippingRegion(NULL);
	puts("PASS single clipped copy and all four margins");

	const uint32 colors[] = {0xffcc5522, 0xff224466, 0xffaa33dd, 0xff224466};
	// Painter ignores an option it does not know, while a draw with one is
	// never copied by the GPU: the identical CPU operation as a timing
	// control. The bilinear filter has nothing to do at one to one and must
	// not get in the way of the copy.
	const uint32 kUnknownOption = 0x40000000;
	for (int pass = 0; pass < 4; pass++) {
		// Alternate both sides so an old frame cannot pass.
		for (int y = 0; y < height; y++) {
			uint32* row = bits + (y + 3) * pitch + 7;
			std::fill_n(row, width / 2, colors[pass]);
			std::fill_n(row + width / 2, width - width / 2, ~colors[pass] | 0xff000000);
		}
		uint32 flags = B_DEVICE_PIXEL_BITMAP;
		if (pass == 0 || pass == 3)
			flags |= kUnknownOption;
		else if (pass == 2)
			flags |= B_FILTER_BITMAP_BILINEAR;
		bigtime_t start = 0, cpu = -1;
		for (int frame = -3; frame < 60; frame++) {
			if (frame == 0) {
				cpu = server_cpu();
				start = system_time();
			}
			view->DrawBitmap(&bitmap, source, destination, flags);
			view->Sync();
		}
		bigtime_t elapsed = system_time() - start;
		bigtime_t endCPU = server_cpu();
		printf("%dx%d %s %.3f ms/draw including Sync", width, height,
			(flags & kUnknownOption) == 0 ? "eligible" : "control",
			elapsed / 60000.0);
		if (cpu >= 0 && endCPU >= cpu)
			printf(", app_server CPU %.3f ms/draw", (endCPU - cpu) / 60000.0);
		printf("\n");
		if (!matches(screen, 100, 130, colors[pass])
			|| !matches(screen, int(window->Frame().right) - 40, 130, ~colors[pass]))
			return false;
	}
	// A program that knows nothing of densities, with a frame of exactly the
	// view's pixels: one to one at whole scales without asking for it.
	const float scale = screen.DeviceScale();
	if (scale == floorf(scale)) {
		for (int y = 0; y < height; y++) {
			uint32* row = bits + (y + 3) * pitch + 7;
			std::fill_n(row, width / 2, 0xff66aa11u);
			std::fill_n(row + width / 2, width - width / 2, 0xff1166aau);
		}
		view->DrawBitmap(&bitmap, source, destination, 0);
		view->Sync();
		if (!matches(screen, 100, 130, 0xff66aa11u)
			|| !matches(screen, int(window->Frame().right) - 40, 130, 0xff1166aau))
			return false;
		view->DrawBitmap(&bitmap, source, destination, B_DEVICE_PIXEL_BITMAP);
		puts("PASS plain draw of a frame with the view's pixels");
	}
	BRegion clip(destination);
	clip.Exclude(BRect(45, 40, 95, 90));
	view->ConstrainClippingRegion(&clip);
	std::fill_n(bits, pitch * (height + 8), 0xff274827u);
	view->DrawBitmap(&bitmap, source, destination, B_DEVICE_PIXEL_BITMAP);
	view->Sync();
	return matches(screen, 165, 130, 0xff274827u)
		&& matches(screen, 100, 130, scale == floorf(scale) ? 0xff66aa11u : colors[3]);
}


int
main()
{
	BApplication app("application/x-vnd.airOS-bitmap-copy-test");
	BScreen screen;
	BRect frame(40, 70, std::min(1239.0f, screen.Frame().right - 40),
		std::min(779.0f, screen.Frame().bottom - 30));
	if (frame.Width() < 300 || frame.Height() < 200)
		return 77;
	int width = int((frame.Width() + 1) * screen.DeviceScale()) + 16;
	int height = int((frame.Height() + 1) * screen.DeviceScale()) + 8;
	int pitch = (width + 31) & ~15;
	size_t size = (pitch * height * 4 + B_PAGE_SIZE - 1) & ~(size_t)(B_PAGE_SIZE - 1);
	void* pixels;
	area_id area = create_area("bitmap test", &pixels, B_ANY_ADDRESS, size,
		B_NO_LOCK, B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
	if (area < 0)
		return 1;
	bool ok;
	{
		BBitmap bitmap(area, 0, BRect(0, 0, width - 1, height - 1), 0, B_RGBA32, pitch * 4);
		if (bitmap.InitCheck() != B_OK)
			return 1;
		BWindow* window = new BWindow(frame, "Bitmap copy test", B_TITLED_WINDOW,
			B_NOT_CLOSABLE | B_NOT_RESIZABLE);
		BView* view = new BView(window->Bounds(), "bitmap", B_FOLLOW_NONE, 0);
		window->AddChild(view);
		window->Show();
		snooze(400000);
		if (!window->Lock())
			return 1;
		ok = exercise(screen, window, view, bitmap);
		window->Quit();
	}
	delete_area(area);
	printf("%s cloned bitmap, padded rows, device scale and clipping hole\n",
		ok ? "PASS" : "FAIL");
	return ok ? 0 : 1;
}
