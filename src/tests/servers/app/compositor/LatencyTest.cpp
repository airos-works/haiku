/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

// Time a synthetic event from posting to this window until its marker
// reaches the published display buffer. No global input, screenshots or
// forced compositor flushes in the timed path. Run unobscured on i915 or
// amdgpu_kms or rpi_display. --capture checks the workload on QEMU without timing it.
#include <algorithm>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <vector>

#include <Application.h>
#include <Bitmap.h>
#include <DirectWindow.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>

#include "I915Blitter.h"
#include "PiDisplay.h"
#include "amdgpu_drm.h"


static BPoint sOrigin(48, 64);
static const BRect kMarker(8, 8, 17, 17);
static const int kStep = 16;


static uint32
marker(int sequence)
{
	return 0x357b90 + sequence % 64;
}


class Scanout {
public:
	~Scanout()
	{
		if (fMap.address) {
			drm_haiku_unmap unmap = {};
			unmap.address = fMap.address;
			I915::Ioctl(fFD, DRM_HAIKU_IOCTL_UNMAP, &unmap);
		}
		if (fFD >= 0)
			close(fFD);
	}

	bool Open(BScreen& screen)
	{
		fScale = screen.DeviceScale();
		fFD = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
		if (fFD < 0)
			return fPi.Open();
		drm_haiku_device_info info = {};
		fTarget.op = DRM_HAIKU_SCANOUT_GET;
		if (I915::Ioctl(fFD, DRM_HAIKU_IOCTL_DEVICE_INFO, &info) != B_OK
			|| I915::Ioctl(fFD, DRM_HAIKU_IOCTL_SCANOUT, &fTarget) != B_OK
			|| fTarget.pitch % 4 || fTarget.width > fTarget.pitch / 4
			|| (uint64)fTarget.height * fTarget.pitch > fTarget.size)
			return false;

		if (info.vendor_id == 0x8086) {
			drm_i915_gem_mmap_offset offset = {};
			offset.handle = fTarget.handle;
			offset.flags = I915_MMAP_OFFSET_WB;
			if (I915::Ioctl(fFD, DRM_IOCTL_I915_GEM_MMAP_OFFSET, &offset) != B_OK)
				return false;
			fMap.offset = offset.offset;
		} else if (info.vendor_id == 0x1002) {
			drm_amdgpu_gem_mmap offset = {};
			offset.in.handle = fTarget.handle;
			if (I915::Ioctl(fFD, DRM_IOCTL_AMDGPU_GEM_MMAP, &offset) != B_OK)
				return false;
			fMap.offset = offset.out.addr_ptr;
		} else
			return false;
		fMap.size = (fTarget.size + B_PAGE_SIZE - 1) & ~(uint64)(B_PAGE_SIZE - 1);
		return I915::Ioctl(fFD, DRM_HAIKU_IOCTL_MAP, &fMap) == B_OK && fMap.address;
	}

	bool Matches(BScreen& screen, BPoint point, uint32 color) const
	{
		if (fPi.Mapped()) {
			uint32 x = (uint32)(point.x * fScale);
			uint32 y = (uint32)(point.y * fScale);
			return x < fPi.Width() && y < fPi.Height() && fPi.Pixel(x, y) == color;
		}
		if (!fMap.address) {
			BRect box(point, point + BPoint(1, 1));
			BBitmap* bitmap = NULL;
			bool ok = screen.GetBitmap(&bitmap, false, &box) == B_OK
				&& bitmap && bitmap->ColorSpace() == B_RGB32
				&& (*(const uint32*)bitmap->Bits() & 0xffffff) == color;
			delete bitmap;
			return ok;
		}
		uint32 x = (uint32)(point.x * fScale);
		uint32 y = (uint32)(point.y * fScale);
		if (x >= fTarget.width || y >= fTarget.height)
			return false;
		const volatile uint32* row = (const volatile uint32*)
			(addr_t)(fMap.address + (uint64)y * fTarget.pitch);
		return (row[x] & 0xffffff) == color;
	}

	bool Unchanged() const
	{
		if (fPi.Mapped())
			return fPi.Unchanged();
		drm_haiku_scanout current = {};
		current.op = DRM_HAIKU_SCANOUT_GET;
		return I915::Ioctl(fFD, DRM_HAIKU_IOCTL_SCANOUT, &current) == B_OK
			&& current.generation == fTarget.generation;
	}

private:
	PiDisplay fPi;
	int fFD = -1;
	float fScale = 1;
	drm_haiku_map fMap = {};
	drm_haiku_scanout fTarget = {};
};


class TestView : public BView {
public:
	TestView(BRect bounds)
		:
		BView(bounds, "latency", B_FOLLOW_NONE, B_WILL_DRAW)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
		SetLowColor(29, 39, 53);
	}

	void Draw(BRect update) override
	{
		FillRect(update, B_SOLID_LOW);
		SetHighColor(218, 230, 241);
		DrawString("Compositor latency", BPoint(28, 18));
		for (int i = 0; i < 4; i++) {
			char text[64];
			snprintf(text, sizeof(text), "Line %03d     abcdefghijklmnop", line + i);
			DrawString(text, BPoint(10, 42 + i * 18));
		}
		uint32 color = marker(sequence);
		SetHighColor(color >> 16, color >> 8, color);
		FillRect(kMarker);
	}

	int sequence = 0;
	int line = 0;
};


// A quiet direct client on a different output must not expand every
// edit on the test window to cover both displays.
class PeerWindow : public BDirectWindow {
public:
	PeerWindow(BRect frame)
		:
		BDirectWindow(frame, "Idle direct window", B_TITLED_WINDOW,
			B_DIRECT_DEVICE_PIXELS | B_AVOID_FOCUS | B_NO_WORKSPACE_ACTIVATION
				| B_NOT_CLOSABLE | B_NOT_MINIMIZABLE | B_NOT_RESIZABLE)
	{
	}

	void DirectConnected(direct_buffer_info* info) override
	{
		atomic_set(&fConnected, (info->buffer_state & B_DIRECT_MODE_MASK) != B_DIRECT_STOP
			&& info->clip_list_count > 0);
	}

	bool Connected() { return atomic_get(&fConnected) != 0; }

private:
	int32 fConnected = 0;
};


class TestWindow : public BWindow {
public:
	TestWindow()
		:
		BWindow(BRect(sOrigin, sOrigin + BPoint(255, 105)), "Compositor latency",
			B_NO_BORDER_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
			B_AVOID_FOCUS | B_NO_WORKSPACE_ACTIVATION)
	{
		fView = new TestView(Bounds());
		AddChild(fView);
	}

	void DispatchMessage(BMessage* message, BHandler* handler) override
	{
		int sequence = message->GetInt32("latency sample", -1);
		if (sequence < 0) {
			BWindow::DispatchMessage(message, handler);
			return;
		}
		if (message->what == B_MOUSE_MOVED) {
			MoveTo(sOrigin + BPoint((sequence % 2) * kStep, 0));
			return;
		}
		fView->sequence = sequence;
		if (message->what == B_MOUSE_WHEEL_CHANGED) {
			fView->line++;
			fView->Invalidate();
		} else
			fView->Invalidate(kMarker);
	}

private:
	TestView* fView;
};


static bool
measure(BScreen& screen, TestWindow* window, const Scanout& output, bool capture)
{
	BPoint sample = sOrigin + kMarker.LeftTop() + BPoint(4, 4);
	const int count = capture ? 6 : 64;
	int sequence = 0;
	snooze(400000);
	if (!output.Matches(screen, sample, marker(0))) {
		fprintf(stderr, "Marker not visible. Keep the test window uncovered.\n");
		return false;
	}
	for (uint32 what : {B_KEY_DOWN, B_MOUSE_WHEEL_CHANGED, B_MOUSE_MOVED}) {
		const char* name = what == B_KEY_DOWN ? "cell update"
			: what == B_MOUSE_MOVED ? "window move" : "scroll redraw";
		std::vector<bigtime_t> times;
		for (int i = 1; i <= count + 4; i++) {
			// Vary arrival phase relative to retrace. Only one event in flight.
			snooze(1800 + (i * 7919) % 17000);
			bool moving = what == B_MOUSE_MOVED;
			BPoint point = sample;
			if (moving)
				point.x += (i % 2) * kStep;
			else
				sequence++;
			BMessage event(what);
			event.AddInt32("latency sample", moving ? i : sequence);
			uint32 expected = marker(sequence);
			if (output.Matches(screen, point, expected))
				return false;
			bigtime_t start = system_time();
			if (window->PostMessage(&event) != B_OK)
				return false;
			while (!output.Matches(screen, point, expected)) {
				if (system_time() - start > 500000) {
					fprintf(stderr, "%s: missing frame %d\n", name, i);
					return false;
				}
				snooze(capture ? 5000 : 200);
			}
			if (i > 4)
				times.push_back(system_time() - start);
		}
		if (capture)
			printf("PASS %s (capture only)\n", name);
		else {
			if (!output.Unchanged())
				return false;
			std::sort(times.begin(), times.end());
			printf("%s: %d samples, median %.2f ms, p95 %.2f ms, max %.2f ms\n",
				name, count, (times[count / 2 - 1] + times[count / 2]) / 2000.0,
				times[(95 * count + 99) / 100 - 1] / 1000.0, times.back() / 1000.0);
		}
	}
	return true;
}


int
main(int argc, char** argv)
{
	BApplication app("application/x-vnd.airOS-compositor-latency-test");
	BScreen screen;
	bool capture = false;
	BRect peerFrame;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--capture") == 0) {
			capture = true;
			continue;
		}
		bool peer = strcmp(argv[i], "--peer") == 0;
		if ((!peer && strcmp(argv[i], "--x") != 0) || i + 1 == argc) {
			fprintf(stderr, "Usage: %s [--capture] [--x left] [--peer left]\n", argv[0]);
			return 1;
		}
		char* end;
		long left = strtol(argv[++i], &end, 10);
		if (end == argv[i] || *end || left < 0 || left > screen.Frame().right)
			return 1;
		if (peer)
			peerFrame.Set(left, 64, left + 1279, 863);
		else
			sOrigin.x = left;
	}
	BRect test(sOrigin, sOrigin + BPoint(255 + kStep, 105));
	if (!screen.Frame().Contains(test) || (peerFrame.IsValid()
			&& (!screen.Frame().Contains(peerFrame) || peerFrame.Intersects(test)))) {
		fprintf(stderr, "Place the windows fully on screen without overlap.\n");
		return 1;
	}
	Scanout output;
	if (!capture && !output.Open(screen)) {
		fprintf(stderr, "No supported display buffer mapping\n");
		return 77;
	}
	PeerWindow* peer = NULL;
	if (peerFrame.IsValid()) {
		peer = new PeerWindow(peerFrame);
		peer->Show();
	}
	TestWindow* window = new TestWindow;
	window->Show();
	bool ok = measure(screen, window, output, capture);
	if (window->Lock())
		window->Quit();
	if (peer) {
		if (!peer->Connected()) {
			fprintf(stderr, "Idle peer did not retain a direct connection.\n");
			ok = false;
		}
		if (peer->Lock())
			peer->Quit();
	}
	return ok ? 0 : 1;
}
