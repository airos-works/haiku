/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

#include <stdio.h>

#include <Application.h>
#include <Autolock.h>
#include <Bitmap.h>
#include <DirectWindow.h>
#include <Locker.h>
#include <Screen.h>
#include <View.h>


// Change a display externally while the window is open. No display settings
// are changed by the test. Keep the sample visible throughout.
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

	bool Check(uint32 color)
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


int
main()
{
	BApplication app("application/x-vnd.airOS-display-change-test");
	BScreen screen;
	BRect frame = screen.Frame();
	DisplayWindow* window = new DisplayWindow(BRect(frame.right - 319,
		frame.bottom - 269, frame.right - 60, frame.bottom - 90));
	window->Show();
	snooze(500000);
	int32 before = window->Changes();
	bool passed = window->Check(0xffb74638);
	if (passed) {
		puts("Ready for a display change (30 seconds)");
		fflush(stdout);
		for (int i = 0; i < 300 && window->Changes() == before; i++)
			snooze(100000);
		snooze(500000);
		passed = window->Changes() > before && window->Check(0xff2584c1);
	}
	if (window->Lock())
		window->Quit();
	printf("%s direct reconnection and capture after display change\n", passed ? "PASS" : "FAIL");
	return passed ? 0 : 1;
}
