/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

// Run unobscured with compositing enabled. Each shape fits easily, but
// retaining both dimensions at their largest would exceed the buffer limit.
#include <stdio.h>
#include <string.h>

#include <Application.h>
#include <Bitmap.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>


static int64
buffer_bytes()
{
	int32 cookie = 0;
	team_info team;
	while (get_next_team_info(&cookie, &team) == B_OK) {
		const char* name = strrchr(team.args, '/');
		if (strncmp(name != NULL ? name + 1 : team.args, "app_server", 10) != 0)
			continue;
		int64 bytes = 0;
		area_info area;
		ssize_t areaCookie = 0;
		while (get_next_area_info(team.team, &areaCookie, &area) == B_OK) {
			if (strcmp(area.name, "window buffer") == 0)
				bytes += area.size;
		}
		return bytes;
	}
	return -1;
}


static bool
check_frame(BWindow* window, BView* view, int32 width, int32 height,
	rgb_color color)
{
	if (!window->Lock())
		return false;
	window->ResizeTo(width - 1, height - 1);
	view->SetViewColor(color);
	view->Invalidate();
	window->Sync();
	window->Unlock();

	BScreen screen;
	// Check both a retained pixel and the newly exposed part of the window.
	BRect sample(100, 100, width > height ? 400 : 100, width > height ? 100 : 320);
	uint32 first = 0, last = 0;
	uint32 expected = (uint32(color.red) << 16) | (color.green << 8) | color.blue;
	bigtime_t start = system_time();
	bool matched = false;
	do {
		snooze(30000);
		BBitmap* bitmap = NULL;
		if (screen.GetBitmap(&bitmap, false, &sample) == B_OK
			&& bitmap != NULL && bitmap->ColorSpace() == B_RGB32) {
			const uint8* bits = (const uint8*)bitmap->Bits();
			first = *(const uint32*)bits & 0xffffff;
			bits += bitmap->Bounds().IntegerHeight() * bitmap->BytesPerRow();
			last = ((const uint32*)bits)[bitmap->Bounds().IntegerWidth()] & 0xffffff;
			matched = first == expected && last == expected;
		}
		delete bitmap;
	} while (!matched && system_time() - start < 3000000);

	if (!window->Lock())
		return false;
	BRect bounds = window->Bounds();
	window->Unlock();
	matched &= bounds.IntegerWidth() + 1 == width
		&& bounds.IntegerHeight() + 1 == height;
	printf("%s resize to %" B_PRId32 " x %" B_PRId32 " in %.1f ms\n",
		matched ? "PASS" : "FAIL", width, height, (system_time() - start) / 1000.0);
	if (!matched) {
		printf("Expected %06" B_PRIx32 ", got %06" B_PRIx32 " and %06" B_PRIx32
			" at %.0f x %.0f\n", expected, first, last, bounds.Width() + 1,
			bounds.Height() + 1);
	}
	return matched;
}


int
main()
{
	BApplication app("application/x-vnd.airOS-compositor-resize-test");
	BWindow* window = new BWindow(BRect(40, 40, 295, 295), "Resize test",
		B_NO_BORDER_WINDOW_LOOK, B_NORMAL_WINDOW_FEEL, 0);
	BView* view = new BView(window->Bounds(), "sample", B_FOLLOW_ALL, 0);
	window->AddChild(view);
	window->Show();
	snooze(350000);

	// Compare two equal-area shapes while the rest of the desktop is idle.
	int64 start = buffer_bytes();
	bool passed = check_frame(window, view, 3072, 256, {227, 31, 42, 255});
	int64 wide = buffer_bytes() - start;
	passed &= check_frame(window, view, 256, 3072, {42, 31, 227, 255});
	int64 tall = buffer_bytes() - start;
	bool compact = wide > 0 && tall > 0 && tall <= wide * 2;
	printf("%s additional window buffer bytes: wide %" B_PRId64
		", tall %" B_PRId64 "\n", compact ? "PASS" : "FAIL", wide, tall);
	passed &= compact;

	passed &= check_frame(window, view, 12288, 256, {227, 31, 42, 255});
	passed &= check_frame(window, view, 256, 12288, {42, 31, 227, 255});
	passed &= check_frame(window, view, 512, 384, {31, 227, 42, 255});
	if (window->Lock())
		window->Quit();
	return passed ? 0 : 1;
}
