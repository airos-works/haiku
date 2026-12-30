/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

// Run unobscured with compositing and focus animations enabled. Sample
// intermediate frames as well as the settled result of each operation.
#include <stdio.h>
#include <string.h>

#include <Application.h>
#include <Bitmap.h>
#include <DirectWindow.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>

#include "DisplayBuffer.h"


static const uint32 kFront = 0x1957cc;
static const uint32 kBack = 0xeeb519;


class SlowView : public BView {
public:
	SlowView(BRect bounds)
		:
		BView(bounds, "slow", B_FOLLOW_ALL, B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE)
	{
		// The server clears the update to magenta before calling Draw().
		SetViewColor(255, 0, 255);
	}

	void Draw(BRect update) override
	{
		snooze(8000);
		SetHighColor(25, 87, 204);
		FillRect(update);
	}
};


static bool
watch(BScreen& screen, DisplayBuffer& display, int x, uint32 expected, const char* operation)
{
	BRect point(x, 180, x + 1, 181);
	float scale = screen.DeviceScale();
	bigtime_t end = system_time() + 140000;
	int samples = 0, flashes = 0;
	uint32 pixel = 0, bad = 0;
	do {
		if (display.Mapped())
			pixel = display.Pixel(x * scale, 180 * scale);
		else {
			BBitmap* bitmap = NULL;
			if (screen.GetBitmap(&bitmap, false, &point) != B_OK || !bitmap
				|| bitmap->ColorSpace() != B_RGB32) {
				delete bitmap;
				return false;
			}
			pixel = *(const uint32*)bitmap->Bits() & 0xffffff;
			delete bitmap;
		}
		samples++;
		if (pixel != kFront && pixel != kBack) {
			bad = pixel;
			flashes++;
		}
		snooze(1000);
	} while (system_time() < end);

	bool ok = samples > 1 && flashes == 0 && pixel == expected
		&& (!display.Mapped() || display.Unchanged());
	printf("%s %s, %d/%d intermediate colors (%06" B_PRIx32 "), final %06" B_PRIx32 "\n",
		ok ? "PASS" : "FAIL", operation, flashes, samples, bad, pixel);
	return ok;
}


static bool
check_windows(BScreen& screen, DisplayBuffer& display, bool direct)
{
	puts(direct ? "Screen-layout window buffer" : "Ordinary window buffer");
	BWindow* back = new BWindow(BRect(60, 80, 450, 340), "Behind", B_TITLED_WINDOW, 0);
	BView* view = new BView(back->Bounds(), "back", B_FOLLOW_ALL, 0);
	view->SetViewColor(238, 181, 25);
	back->AddChild(view);
	back->Show();
	snooze(350000);
	// A direct window can also use ordinary view updates. Its screen-layout
	// buffer is polled even when the view hasn't posted new damage.
	BRect frame(100, 120, 300, 300);
	BWindow* front = direct
		? new BDirectWindow(frame, "Direct", B_TITLED_WINDOW, B_DIRECT_DEVICE_PIXELS)
		: new BWindow(frame, "In front", B_TITLED_WINDOW, 0);
	front->AddChild(new SlowView(front->Bounds()));
	front->Show();
	snooze(350000);

	back->Activate();
	bool ok = watch(screen, display, 180, kBack, "activate back");
	front->Activate();
	ok &= watch(screen, display, 180, kFront, "activate front");
	for (int i = 0; i < 4; i++) {
		bool grow = i % 2 == 0;
		if (!front->Lock())
			return false;
		front->ResizeTo(grow ? 300 : 200, 180);
		front->Sync();
		front->Unlock();
		ok &= watch(screen, display, 360, grow ? kFront : kBack, grow ? "grow" : "shrink");
	}

	if (front->Lock())
		front->Quit();
	if (back->Lock())
		back->Quit();
	return ok;
}


int
main(int argc, char** argv)
{
	BApplication app("application/x-vnd.airOS-compositor-flicker-test");
	BScreen screen;
	DisplayBuffer display;
	if (argc > 2 || (argc == 2 && strcmp(argv[1], "--display") != 0)) {
		fprintf(stderr, "Usage: %s [--display]\n", argv[0]);
		return 1;
	}
	if (argc == 2 && !display.Open())
		return 77;
	if (display.Mapped() && (display.Width() <= 360 * screen.DeviceScale()
		|| display.Height() <= 180 * screen.DeviceScale()))
		return 77;

	bool ok = check_windows(screen, display, false);
	ok &= check_windows(screen, display, true);
	return ok ? 0 : 1;
}
