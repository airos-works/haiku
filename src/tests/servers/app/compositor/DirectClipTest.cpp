/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

#include <stdio.h>
#include <string.h>

#include <Application.h>
#include <Autolock.h>
#include <Bitmap.h>
#include <Locker.h>
#include <DirectWindow.h>
#include <Screen.h>
#include <View.h>

#include "DisplayBuffer.h"


// A WebKit-style window can use ordinary damaged view updates without
// connecting to the display. Exercise both public constructors.
class ViewWindow : public BDirectWindow {
public:
	using BDirectWindow::BDirectWindow;

	void DirectConnected(direct_buffer_info*) override
	{
		atomic_add(&connections, 1);
	}

	int32 connections = 0;
};


// Vary the spacing so that the two draws can land on opposite sides
// of a shadow flip. Taking the snapshot must wait for the second draw,
// even if the previous frame is still on its way to the display.
static bool
check_capture(BScreen& screen, BView* view, DisplayBuffer& display)
{
	uint32 p = uint32(100 * screen.DeviceScale());
	if (p >= display.Width() || p >= display.Height())
		return false;
	auto paint = [view](uint32 color) {
		if (!view->LockLooper())
			return false;
		view->SetHighColor(color >> 16, color >> 8, color);
		view->FillRect(BRect(50, 30, 80, 60));
		view->Sync();
		view->UnlockLooper();
		return true;
	};
	for (int i = 0; i < 48; i++) {
		if (!paint(0x5a7230 + i))
			return false;
		snooze(9000 + (i * 773) % 7400);
		uint32 expected = 0xe84406 + i;
		if (!paint(expected))
			return false;

		BRect box(100, 100, 103, 103);
		BBitmap* bitmap = NULL;
		bool ok = screen.GetBitmap(&bitmap, false, &box) == B_OK
			&& bitmap && bitmap->ColorSpace() == B_RGB32;
		uint32 captured = ok ? *(const uint32*)bitmap->Bits() & 0xffffff : 0;
		uint32 shown = display.Pixel(p, p);
		delete bitmap;
		if (captured != expected || shown != expected) {
			fprintf(stderr, "FAIL pair %d expected %06" B_PRIx32 ", captured %06"
				B_PRIx32 ", displayed %06" B_PRIx32 "\n", i, expected, captured, shown);
			return false;
		}
	}
	if (!display.Unchanged())
		return false;
	puts("PASS second draw in 48 consecutive capture and display checks");
	return true;
}


static bool
check_view_updates(bool typed, DisplayBuffer& display)
{
	BRect frame(40, 60, 339, 229);
	uint32 flags = B_NO_DIRECT_CONNECTION | B_DIRECT_DEVICE_PIXELS | B_NOT_CLOSABLE;
	ViewWindow* window = typed
		? new ViewWindow(frame, "View updates", B_TITLED_WINDOW, flags)
		: new ViewWindow(frame, "View updates", B_TITLED_WINDOW_LOOK, B_NORMAL_WINDOW_FEEL,
			flags);
	BView* view = new BView(window->Bounds(), "page", B_FOLLOW_ALL, 0);
	view->SetViewColor(B_TRANSPARENT_COLOR);
	window->AddChild(view);
	bool ok = window->Flags() == (uint32)((flags & ~B_NO_DIRECT_CONNECTION)
		| B_ASYNCHRONOUS_CONTROLS);
	window->Show();
	snooze(300000);

	BScreen screen;
	for (int i = 0; i < 3 && ok; i++) {
		if (!window->Lock())
			return false;
		view->SetHighColor(35 + i, 70, 120);
		view->FillRect(i == 0 ? view->Bounds() : BRect(50, 30, 80, 60));
		view->Sync();
		window->Unlock();
		snooze(50000);

		// One changed point and one untouched point in logical coordinates.
		for (int x = 100; x <= 150; x += 50) {
			BRect sample(x, 100, x + 4, 104);
			BBitmap* bitmap = NULL;
			if (screen.GetBitmap(&bitmap, false, &sample) != B_OK || !bitmap
				|| bitmap->ColorSpace() != B_RGB32)
				ok = false;
			else {
				const uint8* pixel = (const uint8*)bitmap->Bits();
				if (pixel[2] != (x == 100 ? 35 + i : 35) || pixel[1] != 70
					|| pixel[0] != 120)
					ok = false;
			}
			delete bitmap;
		}
	}
	if (ok && typed && display.Mapped())
		ok = check_capture(screen, view, display);
	ok &= atomic_get(&window->connections) == 0;
	if (window->Lock())
		window->Quit();
	printf("%s view updates without direct connection (%s)\n", ok ? "PASS" : "FAIL",
		typed ? "type" : "look and feel");
	return ok;
}


// Exercise app_server's direct-window polling concurrently with ordinary
// view drawing. A resizable window's content excludes the resize handle,
// so its visible content region needs more than the inline rectangle.
class ClipWindow : public BDirectWindow {
public:
	ClipWindow()
		:
		BDirectWindow(BRect(40, 60, 339, 229), "Direct clipping test",
			B_TITLED_WINDOW, B_DIRECT_DEVICE_PIXELS | B_NOT_CLOSABLE
				| B_NOT_ZOOMABLE | B_NOT_MINIMIZABLE)
	{
		fView = new BView(Bounds(), "drawing", B_FOLLOW_ALL, 0);
		fView->SetViewColor(B_TRANSPARENT_COLOR);
		AddChild(fView);
	}

	void DirectConnected(direct_buffer_info* info) override
	{
		BAutolock locker(fDirectLock);
		fBits = NULL;
		if ((info->buffer_state & B_DIRECT_MODE_MASK) == B_DIRECT_STOP
			|| info->clip_list_count == 0 || info->bits_per_pixel != 32
			|| info->pixel_format != B_RGB32)
			return;
		atomic_add(&fConnections, 1);
		// Retain only a small sample fully inside the allowed clip.
		float scale = info->device_scale / 100.0f;
		if (scale <= 0)
			return;
		// Keep (105, 105) on a uniform background even with backdrop
		// blur. The five-tap filter and interpolation read adjacent
		// eight-pixel tiles on both sides of the sample.
		fStart = int32(75 * scale);
		fEnd = int32(136 * scale) - 1;
		fLower = int32(550 * scale);
		bool lower = false;
		for (uint32 i = 0; i < info->clip_list_count; i++) {
			const clipping_rect& r = info->clip_list[i];
			if (r.left <= fStart && r.top <= fLower && r.right >= fEnd
				&& r.bottom >= fLower + 3)
				lower = true;
			if (r.left <= fStart && r.top <= fStart && r.right >= fEnd
				&& r.bottom >= fEnd) {
				fBits = (uint8*)info->bits;
				fPitch = info->bytes_per_row;
			}
		}
		if (!lower)
			fLower = -1;
	}

	bool PaintDirect(uint32 color = 0xff1a77cc, bool lower = false)
	{
		BAutolock locker(fDirectLock);
		if (fBits == NULL || (lower && fLower < 0))
			return false;
		int32 first = lower ? fLower : fStart;
		int32 last = lower ? fLower + 3 : fEnd;
		for (int32 y = first; y <= last; y++) {
			uint32* row = (uint32*)(fBits + y * fPitch);
			for (int32 x = fStart; x <= fEnd; x++)
				row[x] = color;
		}
		return true;
	}

	int32 Connections() { return atomic_get(&fConnections); }

	void Draw(int32 step)
	{
		if (!Lock())
			return;
		ResizeTo(280 + step % 21, 160 + step % 11);
		for (int32 i = 0; i < 12; i++) {
			fView->SetHighColor(42, 87, 112 + i);
			fView->FillRect(fView->Bounds());
			fView->Sync();
		}
		Unlock();
	}

private:
	BView*	fView;
	int32	fConnections = 0;
	BLocker	fDirectLock;
	uint8*	fBits = NULL;
	int32	fPitch;
	int32	fStart;
	int32	fEnd;
	int32	fLower;
};


static int32
capture(void*)
{
	BScreen screen;
	BRect sample(100, 100, 119, 119);
	int32 matches = 0;
	for (int32 i = 0; i < 120; i++) {
		BBitmap* bitmap = NULL;
		if (screen.GetBitmap(&bitmap, false, &sample) == B_OK
			&& bitmap != NULL && bitmap->ColorSpace() == B_RGB32) {
			const uint8* pixel = (const uint8*)bitmap->Bits();
			if (pixel[2] == 42 && pixel[1] == 87 && pixel[0] >= 112 && pixel[0] <= 123)
				matches++;
			else if (i % 30 == 0)
				printf("capture %" B_PRId32 " got RGB %u %u %u\n",
					i, pixel[2], pixel[1], pixel[0]);
		}
		delete bitmap;
		snooze(5000);
	}
	return matches;
}


// A test server can withhold screen-layout buffers for several seconds.
// Wait for the callback before resizing or drawing. Either operation could
// rebuild the clipping and hide a missing retry.
static bool
check_recovery(ClipWindow* window, bigtime_t moveAfter)
{
	bigtime_t start = system_time();
	bool moved = false;
	while (!window->Connections() && system_time() - start < 8000000) {
		if (!moved && system_time() - start >= moveAfter) {
			if (!window->Lock())
				return false;
			window->MoveBy(5, 0);
			window->Sync();
			window->Unlock();
			moved = true;
		}
		snooze(10000);
	}
	bool connected = window->Connections() > 0;
	printf("%s direct connection after %.1f ms, moved %s\n",
		connected ? "PASS" : "FAIL", (system_time() - start) / 1000.0,
		moved ? "yes" : "no");
	return connected;
}


// Publish an unannounced write while small redraws on another window
// are using the display flush. Neither path may starve the other or
// consume a direct write without presenting it.
static bool
check_peer(ClipWindow* window, DisplayBuffer& display)
{
	BScreen screen;
	BRect frame(380, 134, 615, 361);
	if (!screen.Frame().Contains(frame)) {
		printf("SKIP unrelated view edits (screen too small)\n");
		return true;
	}
	float scale = screen.DeviceScale();
	uint32 direct = uint32(105 * scale);
	uint32 x = uint32((frame.left + 25) * scale);
	uint32 y = uint32((frame.top + 25) * scale);
	if (x >= display.Width() || y >= display.Height())
		return false;

	BWindow* peer = new BWindow(frame, "View edits", B_NO_BORDER_WINDOW_LOOK,
		B_NORMAL_WINDOW_FEEL, B_AVOID_FOCUS | B_NO_WORKSPACE_ACTIVATION);
	BView* view = new BView(peer->Bounds(), "edit", 0, 0);
	view->SetViewColor(30, 40, 50);
	peer->AddChild(view);
	peer->Show();
	snooze(2600000);

	bool ok = true;
	const uint32 colors[] = {0x8c314b, 0x39a3d0};
	for (uint32 color : colors) {
		uint32 marker = color ^ 0xffffff;
		if (!window->PaintDirect(0xff000000 | color)) {
			ok = false;
			break;
		}
		// Keep the disjoint edits coming past the quiet poll deadline.
		// Read the published pixels directly so capture cannot hide a miss.
		int step = 0;
		bigtime_t end = system_time() + 400000;
		while (system_time() < end) {
			if (!peer->Lock())
				return false;
			view->SetHighColor(marker >> 16, marker >> 8, marker);
			view->FillRect(BRect(20, 20, 30, 30));
			view->SetHighColor((step++ & 1) ? 70 : 140, 134, 54);
			view->FillRect(BRect(40, 40, 80, 60));
			view->Sync();
			peer->Unlock();
			snooze(8000);
		}
		ok &= display.Pixel(direct, direct) == color && display.Pixel(x, y) == marker;
	}
	if (peer->Lock())
		peer->Quit();
	ok &= display.Unchanged();
	printf("%s direct writes beside unrelated view edits\n", ok ? "PASS" : "FAIL");
	return ok;
}


// Checking through GetBitmap would wake the compositor. Wait for idle
// polling to discover the writes on its own, including under an overlay.
static bool
check_overlay(ClipWindow* window, DisplayBuffer& display)
{
	BScreen screen;
	uint32 p = (uint32)(105 * screen.DeviceScale());
	if (p >= display.Width() || p >= display.Height())
		return false;

	auto matches = [&](uint32 color, bool blended) {
		uint32 seen = display.Pixel(p, p);
		for (int shift = 0; shift < 24; shift += 8) {
			int expected = (color >> shift) & 255;
			if (blended)
				expected = (expected + ((0xd42858 >> shift) & 255)) / 2;
			int channel = (seen >> shift) & 255;
			if (channel < expected - 1 || channel > expected + 1) {
				printf("Direct write %06" B_PRIx32 "%s produced %06" B_PRIx32 "\n",
					color, blended ? " under overlay" : "", seen);
				return false;
			}
		}
		return true;
	};

	auto check = [&](uint32 color, bool blended) {
		if (!window->PaintDirect(color | 0xff000000))
			return false;
		snooze(400000);
		return matches(color, blended);
	};

	// On large displays exercise both halves of an idle direct buffer.
	// Write each half separately so detecting the first edit cannot
	// hide starvation of the second half during quiet polling.
	bool large = screen.Frame().Contains(BRect(40, 60, 839, 659))
		&& 800 * 600 * screen.DeviceScale() * screen.DeviceScale() >= 1024 * 1024;
	if (large && window->Lock()) {
		window->ResizeTo(799, 599);
		window->Unlock();
		snooze(2600000);
		if (!window->PaintDirect(0xffca1234, true))
			return false;
		snooze(400000);
		uint32 y = (uint32)(550 * screen.DeviceScale()) + 1;
		if (y >= display.Height() || (display.Pixel(p, y) & 0xffffff) != 0xca1234) {
			fprintf(stderr, "Missed lower idle direct write\n");
			return false;
		}
	}

	// Wait past the long-idle threshold. The next write must still
	// appear without an invalidation or a synchronous capture.
	snooze(2400000);
	bool ok = check(0x1476cc, false) && check(0x42c064, false);
	BWindow* overlay = new BWindow(BRect(68, 74, 200, 150), "Overlay",
		B_TITLED_WINDOW, B_NOT_CLOSABLE | B_TRANSPARENT_WINDOW);
	BView* view = new BView(overlay->Bounds(), "overlay", 0, 0);
	view->SetViewColor(0xd4, 0x28, 0x58, 128);
	overlay->AddChild(view);
	overlay->Show();
	snooze(800000);
	ok &= check(0x1476cc, true) && check(0x42c064, true);

	// Keep another part of the same buffer busy. Small repaints must
	// neither postpone the idle deadline nor consume the unseen write.
	snooze(400000);
	ok &= window->PaintDirect(0xff337db9);
	bigtime_t until = system_time() + 400000;
	int frame = 0;
	while (system_time() < until) {
		if (!overlay->Lock())
			return false;
		view->SetHighColor((frame++ & 1) ? 255 : 0, 55, 72);
		view->FillRect(BRect(95, 40, 120, 60));
		view->Sync();
		overlay->Unlock();
		snooze(8000);
	}
	ok &= matches(0x337db9, true);
	if (overlay->Lock())
		overlay->Quit();
	snooze(800000);
	ok &= check(0x1476cc, false) && display.Unchanged();
	printf("%s idle direct writes before, under and after translucent overlay\n",
		ok ? "PASS" : "FAIL");
	return ok;
}


static bool
check_direct_effect(ClipWindow* window)
{
	// The second write exactly matches the *displayed* color of the first
	// write. Comparing unfiltered source to output would miss that update.
	window_effect effect;
	effect.frame = BRect(35, 15, 95, 75);
	effect.color = window_color_matrix::Gain(0.5f);
	if (!window->PaintDirect(0xff2080cc) || set_window_effects(window, &effect, 1) != B_OK)
		return false;
	auto check = [](uint32 expected) {
		BScreen screen;
		BRect sample(105, 105, 105, 105);
		BBitmap* bitmap = NULL;
		bool ok = screen.GetBitmap(&bitmap, false, &sample) == B_OK && bitmap != NULL;
		uint32 pixel = ok ? *(const uint32*)bitmap->Bits() & 0xffffff : 0;
		delete bitmap;
		if (pixel != expected)
			fprintf(stderr, "Expected %06" B_PRIx32 ", captured %06" B_PRIx32 "\n",
				expected, pixel);
		return pixel == expected;
	};
	bool ok = check(0x104066) && window->PaintDirect(0xff104066) && check(0x082033);
	ok &= set_window_effects(window, NULL, 0) == B_OK && check(0x104066);
	printf("%s direct updates under a color effect and reset\n", ok ? "PASS" : "FAIL");
	return ok;
}


int
main(int argc, char** argv)
{
	BApplication app("application/x-vnd.airOS-direct-clip-test");
	DisplayBuffer display;
	bool piOnly = argc == 2 && !strcmp(argv[1], "--rpi-display");
	if ((piOnly || (argc == 2 && !strcmp(argv[1], "--display"))) && !display.Open(piOnly))
		return 77;
	if (!check_view_updates(true, display) || !check_view_updates(false, display))
		return 1;
	ClipWindow* window = new ClipWindow();
	window->Show();
	if (argc == 2 && !display.Mapped()) {
		bigtime_t moveAfter = B_INFINITE_TIMEOUT;
		if (!strcmp(argv[1], "--recover-move"))
			moveAfter = 3500000;
		else if (!strcmp(argv[1], "--recover-late"))
			moveAfter = 7000000;
		else if (strcmp(argv[1], "--recover") != 0)
			return 1;
		if (!check_recovery(window, moveAfter)) {
			if (window->Lock())
				window->Quit();
			return 1;
		}
	} else {
		for (int i = 0; i < 100 && !window->Connections(); i++)
			snooze(10000);
	}
	// The opening transition samples a scaled version of the window.
	snooze(400000);

	window->Draw(0);
	thread_id reader = spawn_thread(capture, "direct clip capture", B_NORMAL_PRIORITY, NULL);
	if (reader < 0 || resume_thread(reader) != B_OK)
		return 1;
	for (int32 step = 0; step < 120; step++)
		window->Draw(step);

	status_t matches = 0;
	status_t result = wait_for_thread(reader, &matches);
	// No view invalidation accompanies the direct write. Polling must
	// still pick up the pixels using the latest clip after the resizes.
	snooze(100000);
	bool updated = false;
	if (window->PaintDirect()) {
		snooze(100000);
		BScreen screen;
		BRect sample(100, 100, 119, 119);
		BBitmap* bitmap = NULL;
		if (screen.GetBitmap(&bitmap, false, &sample) == B_OK
			&& bitmap != NULL && bitmap->ColorSpace() == B_RGB32) {
			const uint8* pixel = (const uint8*)bitmap->Bits();
			updated = pixel[2] == 26 && pixel[1] == 119 && pixel[0] == 204;
		}
		delete bitmap;
	}
	bool effectOK = check_direct_effect(window);
	int32 connections = window->Connections();
	bool displayOK = !display.Mapped()
		|| (check_peer(window, display) && check_overlay(window, display));
	if (window->Lock())
		window->Quit();
	bool passed = result == B_OK && matches >= 100 && connections > 1 && updated;
	printf("%s direct clip: %" B_PRId32 " connections, %" B_PRId32
		" matching captures, direct update %s\n", passed ? "PASS" : "FAIL",
		connections, matches, updated ? "seen" : "missing");
	return passed && effectOK && displayOK ? 0 : 1;
}
