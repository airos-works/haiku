/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

#include <stdio.h>
#include <string.h>

#include <Accelerant.h>
#include <Application.h>
#include <Autolock.h>
#include <Bitmap.h>
#include <DirectWindow.h>
#include <Locker.h>
#include <Screen.h>
#include <View.h>

#include "DisplayBuffer.h"


// Keep a direct client alive through a mode change or an explicit DPMS
// cycle. With no arguments the test only observes an external change.
class DisplayWindow : public BDirectWindow {
public:
	DisplayWindow(BRect frame)
		:
		BDirectWindow(frame, "Direct display test", B_TITLED_WINDOW,
			B_DIRECT_DEVICE_PIXELS | B_NOT_CLOSABLE | B_NOT_RESIZABLE)
	{
		BView* view = new BView(Bounds(), "sample", B_FOLLOW_ALL, 0);
		view->SetViewColor(B_TRANSPARENT_COLOR);
		AddChild(view);
	}

	void DirectConnected(direct_buffer_info* info) override
	{
		BAutolock locker(fLock);
		fBits = NULL;
		if ((info->buffer_state & B_DIRECT_MODE_MASK) == B_DIRECT_STOP) {
			fStopped = true;
			return;
		}
		if (fStopped && (info->driver_state & B_MODE_CHANGED) != 0
			&& (info->buffer_state & B_BUFFER_RESET) != 0) {
			atomic_add(&fChanges, 1);
			fStopped = false;
		}
		if (!info->device_scale || info->bits_per_pixel != 32 || info->pixel_format != B_RGB32)
			return;
		// Retain one rectangle and its logical center. Both the mapping
		// and the coordinates can change when a display goes away.
		for (uint32 i = 0; i < info->clip_list_count; i++) {
			clipping_rect r = info->clip_list[i];
			if (r.right - r.left < 40 || r.bottom - r.top < 40)
				continue;
			fRect = r;
			fScale = info->device_scale / 100.0f;
			fPitch = info->bytes_per_row;
			fBits = (uint8*)info->bits;
			break;
		}
	}

	int32 Changes() { return atomic_get(&fChanges); }

	bool Check(uint32 color, bool display)
	{
		BRect sample;
		{
			BAutolock locker(fLock);
			if (fBits == NULL)
				return false;
			for (int32 y = fRect.top; y <= fRect.bottom; y++) {
				uint32* row = (uint32*)(fBits + y * fPitch);
				for (int32 x = fRect.left; x <= fRect.right; x++)
					row[x] = color;
			}
			int32 x = int32((fRect.left + fRect.right) / (2 * fScale));
			int32 y = int32((fRect.top + fRect.bottom) / (2 * fScale));
			sample.Set(x, y, x + 2, y + 2);
		}

		BScreen screen;
		if (display) {
			// Map afresh each time. A mode change or wake can replace
			// the scanout even if its dimensions haven't changed.
			DisplayBuffer output;
			if (!output.Open())
				return false;
			uint32 x = uint32(sample.left * screen.DeviceScale());
			uint32 y = uint32(sample.top * screen.DeviceScale());
			if (x >= output.Width() || y >= output.Height())
				return false;
			// Check publication before GetBitmap can force any pending work.
			int tries = 60;
			while (tries-- && output.Pixel(x, y) != (color & 0xffffff))
				snooze(20000);
			if (output.Pixel(x, y) != (color & 0xffffff) || !output.Unchanged())
				return false;
		}
		for (int i = 0; i < 30; i++) {
			snooze(20000);
			BBitmap* bitmap = NULL;
			bool match = screen.GetBitmap(&bitmap, false, &sample) == B_OK
				&& bitmap && bitmap->ColorSpace() == B_RGB32
				&& (*(uint32*)bitmap->Bits() & 0xffffff) == (color & 0xffffff);
			delete bitmap;
			if (match)
				return true;
		}
		return false;
	}

private:
	BLocker			fLock;
	uint8*			fBits = NULL;
	int32			fPitch;
	float			fScale;
	clipping_rect	fRect;
	bool			fStopped = false;
	int32			fChanges = 0;
};


static bool
cycle(BScreen& screen)
{
	bool off = screen.SetDPMS(B_DPMS_OFF) == B_OK;
	snooze(2000000);
	off &= screen.DPMSState() == B_DPMS_OFF;
	// Always try to wake the display, including on a failed request.
	for (int i = 0; i < 3; i++) {
		status_t status = screen.SetDPMS(B_DPMS_ON);
		snooze(2000000);
		if (status == B_OK && screen.DPMSState() == B_DPMS_ON)
			return off;
	}
	return false;
}


int
main(int argc, char** argv)
{
	bool dpms = false, display = false;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--dpms"))
			dpms = true;
		else if (!strcmp(argv[i], "--display"))
			display = true;
		else {
			fprintf(stderr, "Usage: %s [--dpms] [--display]\n", argv[0]);
			return 1;
		}
	}
	BApplication app("application/x-vnd.airOS-display-change-test");
	BScreen screen;
	if (dpms && (!(screen.DPMSCapabilites() & B_DPMS_OFF)
			|| screen.DPMSState() != B_DPMS_ON)) {
		fprintf(stderr, "DPMS needs an active display with power-off support\n");
		return 77;
	}
	if (display) {
		DisplayBuffer probe;
		if (!probe.Open())
			return 77;
	}
	BRect frame = screen.Frame();
	DisplayWindow* window = new DisplayWindow(BRect(frame.right - 319,
		frame.bottom - 269, frame.right - 60, frame.bottom - 90));
	window->Show();
	snooze(500000);
	int32 before = window->Changes();
	bool passed = window->Check(0xffb74638, display);
	if (dpms) {
		const uint32 colors[] = {0xff2584c1, 0xff61c44e, 0xffa34495};
		for (int i = 0; passed && i < 3; i++) {
			passed = cycle(screen) && window->Check(colors[i], display);
			printf("%s DPMS cycle %d, direct pixels after wake\n", passed ? "PASS" : "FAIL",
				i + 1);
		}
	} else if (passed) {
		puts("Ready for a display change (30 seconds)");
		fflush(stdout);
		for (int i = 0; i < 300 && window->Changes() == before; i++)
			snooze(100000);
		snooze(500000);
		passed = window->Changes() > before && window->Check(0xff2584c1, display);
	}
	if (window->Lock())
		window->Quit();
	printf("%s direct client and capture after %s\n", passed ? "PASS" : "FAIL",
		dpms ? "display sleep and wake" : "display reconnection");
	return passed ? 0 : 1;
}
