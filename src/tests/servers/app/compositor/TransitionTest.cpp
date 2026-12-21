/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

// Run on an unobscured composited desktop with at least two workspaces.
// Sample the finished desktop, including the animation between the endpoints.
#include <stdio.h>

#include <Application.h>
#include <Bitmap.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>


static BWindow*
make_window(BRect frame, int32 workspace, rgb_color color)
{
	BWindow* window = new BWindow(frame, "Transition test", B_TITLED_WINDOW,
		B_NOT_CLOSABLE | B_NO_WORKSPACE_ACTIVATION, 1u << workspace);
	BView* view = new BView(window->Bounds(), "sample", B_FOLLOW_ALL, 0);
	view->SetViewColor(color);
	window->AddChild(view);
	window->Show();
	return window;
}


struct Sample {
	int32 red;
	int32 blue;
};


static Sample
sample(BScreen& screen)
{
	Sample result = {};
	BBitmap* bitmap = NULL;
	if (screen.GetBitmap(&bitmap, false) != B_OK || bitmap == NULL)
		return result;
	if (bitmap->ColorSpace() == B_RGB32) {
		for (int32 y = 0; y < bitmap->Bounds().Height(); y += 12) {
			const uint8* row = (const uint8*)bitmap->Bits() + y * bitmap->BytesPerRow();
			for (int32 x = 0; x < bitmap->Bounds().Width(); x += 12) {
				const uint8* pixel = row + 4 * x;
				if (pixel[1] != 31)
					continue;
				if (pixel[2] == 227 && pixel[0] == 42)
					result.red++;
				if (pixel[2] == 42 && pixel[0] == 227)
					result.blue++;
			}
		}
	}
	delete bitmap;
	return result;
}


static bool
observe(BScreen& screen, const char* name, int32 full, bool red, bool slide)
{
	int32 moving = 0;
	bigtime_t until = system_time() + 300000;
	do {
		Sample s = sample(screen);
		if (slide ? (s.red > 0 && s.blue > 0) : (s.red > 0 && s.red < full * 9 / 10))
			moving++;
		snooze(8000);
	} while (system_time() < until);
	Sample end = sample(screen);
	bool correct = red ? end.red == full && end.blue == 0
		: end.red == 0 && end.blue == (slide ? full : 0);
	printf("%s %s, %" B_PRId32 " intermediate frames, red %" B_PRId32
		", blue %" B_PRId32 "\n", correct && moving > 0 ? "PASS" : "FAIL",
		name, moving, end.red, end.blue);
	return correct && moving > 0;
}


int
main()
{
	BApplication app("application/x-vnd.airOS-compositor-transition-test");
	if (count_workspaces() < 2)
		return 77;
	BScreen screen;
	BRect frame = screen.Frame();
	frame.InsetBy(70, 80);
	int32 first = current_workspace();
	int32 second = first == 0 ? 1 : 0;
	BWindow* blue = make_window(frame, second, {42, 31, 227, 255});
	BWindow* red = make_window(frame, first, {227, 31, 42, 255});
	snooze(400000);
	int32 full = sample(screen).red;
	bool success = full > 0;
	red->Minimize(true);
	success &= observe(screen, "minimize", full, false, false);
	red->Minimize(false);
	success &= observe(screen, "restore", full, true, false);
	activate_workspace(second);
	success &= observe(screen, "forward", full, false, true);
	activate_workspace(first);
	success &= observe(screen, "back", full, true, true);

	activate_workspace(second);
	snooze(70000);
	activate_workspace(first);
	snooze(400000);
	Sample end = sample(screen);
	success &= current_workspace() == first && end.red == full && end.blue == 0;
	if (red->Lock())
		red->Quit();
	if (blue->Lock())
		blue->Quit();
	printf("%s transitions including interruption\n", success ? "PASS" : "FAIL");
	return success ? 0 : 1;
}
