/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

// Time a synthetic event from posting to this window until its marker
// reaches the published display buffer. No global input, screenshots or
// forced compositor flushes in the timed path. Run unobscured on a mapped
// display. --capture checks the workload on QEMU without timing it.
#include <algorithm>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

#include <Application.h>
#include <AppServerLink.h>
#include <Bitmap.h>
#include <DirectWindow.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>

#include "DisplayBuffer.h"


static BPoint sOrigin(48, 64);
static BPoint sExtent(255, 105);
static const BRect kMarker(8, 8, 17, 17);
static const int kStep = 16;
static const int kStreamSteps = 60;
static const uint32 kResize = 'rsiz';


static uint32
marker(int sequence)
{
	return 0x357b90 + sequence % 64;
}


class Scanout {
public:
	bool Open(BScreen& screen)
	{
		fScale = screen.DeviceScale();
		return fDisplay.Open();
	}

	bool Matches(BScreen& screen, BPoint point, uint32 color) const
	{
		if (!fDisplay.Mapped()) {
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
		return x < fDisplay.Width() && y < fDisplay.Height() && fDisplay.Pixel(x, y) == color;
	}

	bool Unchanged() const { return fDisplay.Unchanged(); }

	uint32 Read(BPoint point) const
	{
		uint32 x = uint32(point.x * fScale);
		uint32 y = uint32(point.y * fScale);
		if (x >= fDisplay.Width() || y >= fDisplay.Height())
			return 0;
		return fDisplay.Pixel(x, y);
	}

private:
	DisplayBuffer fDisplay;
	float fScale = 1;
};


class TestView : public BView {
public:
	TestView(BRect bounds)
		:
		BView(bounds, "latency", B_FOLLOW_ALL, B_WILL_DRAW)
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


// With a fixed sample point, a ruler attached to the trailing edge tells
// us which move or resize reached the display. Painting a new marker on
// each request would measure that separate repaint instead.
class Ruler : public BView {
public:
	Ruler()
		:
		BView(BRect(sExtent.x - 95, 84, sExtent.x - 16, 99), "ruler",
			B_FOLLOW_RIGHT | B_FOLLOW_TOP, B_WILL_DRAW)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
	}

	void Draw(BRect update) override
	{
		for (int i = 0; i <= kStreamSteps; ++i) {
			uint32 color = marker(i);
			SetHighColor(color >> 16, color >> 8, color);
			FillRect(BRect(70 - i, 0, 70 - i, 15));
		}
	}
};


class TestWindow : public BWindow {
public:
	explicit TestWindow(bool stream)
		:
		BWindow(BRect(sOrigin, sOrigin + sExtent), "Compositor latency",
			B_NO_BORDER_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
			B_AVOID_FOCUS | B_NO_WORKSPACE_ACTIVATION)
	{
		fView = new TestView(Bounds());
		if (stream)
			fView->AddChild(new Ruler());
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
			MoveTo(sOrigin + BPoint(message->GetInt32("delta", (sequence % 2) * kStep), 0));
			return;
		}
		if (message->what == kResize) {
			ResizeTo(sExtent.x + sequence, sExtent.y);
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


// Keep sending at 60 Hz even if a previous event has not reached the screen.
// Report coalesced updates as missing samples. Require the exact endpoints.
static bool
stream(TestWindow* window, const Scanout& output)
{
	snooze(500000);
	for (uint32 what : {uint32(B_KEY_DOWN), uint32(B_MOUSE_WHEEL_CHANGED),
			uint32(B_MOUSE_MOVED), kResize}) {
		const char* name = what == B_KEY_DOWN ? "cell update"
			: what == B_MOUSE_MOVED ? "window move" : what == kResize ? "window resize"
			: "scroll redraw";
		BPoint sample = sOrigin + (what == B_MOUSE_MOVED || what == kResize
			? BPoint(sExtent.x - 24.5f, 90) : BPoint(12, 12));
		std::vector<bigtime_t> times, gaps;
		bigtime_t late = 0;
		// Each pass ends just after a published frame. Vary the start
		// of the next one across the refresh period instead of always
		// giving the renderer the same time to make the next blank.
		const int passes = 4;
		for (int pass = 0; pass < passes; pass++) {
			if (pass)
				snooze(pass * 1000000 / (60 * passes));
			auto position = [pass](int i) { return (pass & 1) ? kStreamSteps - i : i; };
			if (output.Read(sample) != marker(position(0))) {
				fprintf(stderr, "%s: initial marker missing, got %06x\n",
					name, unsigned(output.Read(sample)));
				return false;
			}
			int sent = 0, seen = 0;
			bigtime_t posted[kStreamSteps + 1];
			bigtime_t start = system_time(), previous = 0;
			while (seen < kStreamSteps) {
				bigtime_t now = system_time();
				bigtime_t due = start + sent * 1000000 / 60;
				if (sent < kStreamSteps && now >= due) {
					late = std::max(late, now - due);
					posted[++sent] = now;
					BMessage event(what);
					event.AddInt32("latency sample", position(sent));
					event.AddInt32("delta", position(sent));
					if (window->PostMessage(&event) != B_OK)
						return false;
				}
				uint32 color = output.Read(sample);
				if (color >= marker(0) && color <= marker(kStreamSteps)) {
					int step = position(color - marker(0));
					if (step > seen && step <= sent) {
						now = system_time();
						times.push_back(now - posted[step]);
						if (previous)
							gaps.push_back(now - previous);
						seen = step;
						previous = now;
					}
				}
				if (now - start > 1500000) {
					fprintf(stderr, "%s: reached %d/%d, last color %06x\n",
						name, seen, sent, unsigned(color));
					return false;
				}
				snooze(200);
			}
		}
		if (gaps.empty() || !output.Unchanged())
			return false;
		auto p95 = [](std::vector<bigtime_t>& samples) {
			std::sort(samples.begin(), samples.end());
			return samples[(samples.size() * 95 + 99) / 100 - 1] / 1000.;
		};
		double gap = p95(gaps);
		printf("%s at 60 Hz: %d/%d visible, p95 gap %.2f ms, worst %.2f ms, "
			"p95 latency %.2f ms, max post delay %.2f ms\n", name, int(times.size()),
			passes * kStreamSteps, gap, gaps.back() / 1000., p95(times), late / 1000.);
	}
	return true;
}


static bigtime_t
server_cpu(bigtime_t& compositor, bigtime_t& helpers)
{
	team_id server = BPrivate::AppServerLink().TargetTeam();
	team_usage_info usage;
	if (server < 0 || get_team_usage_info(server, B_TEAM_USAGE_SELF, &usage) != B_OK)
		return -1;
	int32 cookie = 0;
	thread_info thread;
	compositor = helpers = 0;
	while (get_next_thread_info(server, &cookie, &thread) == B_OK) {
		if (!strcmp(thread.name, "compositor"))
			compositor += thread.user_time + thread.kernel_time;
		else if (!strcmp(thread.name, "compositor helper"))
			helpers += thread.user_time + thread.kernel_time;
	}
	return usage.user_time + usage.kernel_time;
}


// Report aggregate app_server time across its threads. Compare a quiet
// desktop with the same desktop plus a static direct window.
static bool
idle_cpu(const char* name)
{
	snooze(3000000);
	bigtime_t start = system_time();
	bigtime_t worker, helpers, workerEnd, helpersEnd;
	bigtime_t before = server_cpu(worker, helpers);
	snooze(3000000);
	bigtime_t after = server_cpu(workerEnd, helpersEnd);
	if (before < 0 || after < before)
		return false;
	double percent = 100.0 / (system_time() - start);
	printf("%s: app_server used %.2f%% of one CPU\n", name, percent * (after - before));
	if (workerEnd >= worker && helpersEnd >= helpers)
		printf("  compositor %.2f%%, helpers %.2f%% of one CPU\n",
			percent * (workerEnd - worker), percent * (helpersEnd - helpers));
	return true;
}


int
main(int argc, char** argv)
{
	BApplication app("application/x-vnd.airOS-compositor-latency-test");
	BScreen screen;
	bool capture = false;
	bool idle = false;
	bool streaming = false;
	bool large = false;
	bool placed = false;
	BRect peerFrame;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--large") == 0) {
			large = true;
			continue;
		}
		if (strcmp(argv[i], "--stream") == 0) {
			streaming = true;
			continue;
		}
		if (strcmp(argv[i], "--idle") == 0) {
			idle = true;
			continue;
		}
		if (strcmp(argv[i], "--capture") == 0) {
			capture = true;
			continue;
		}
		bool small = strcmp(argv[i], "--small-peer") == 0;
		bool peer = small || strcmp(argv[i], "--peer") == 0;
		if ((!peer && strcmp(argv[i], "--x") != 0) || i + 1 == argc) {
			fprintf(stderr, "Usage: %s [--capture | --idle | --stream] [--large] [--x left] "
				"[--peer left | --small-peer left]\n", argv[0]);
			return 1;
		}
		char* end;
		long left = strtol(argv[++i], &end, 10);
		if (end == argv[i] || *end || left < 0 || left > screen.Frame().right)
			return 1;
		if (small)
			peerFrame.Set(left, 64, left + 799, 663);
		else if (peer)
			peerFrame.Set(left, 64, left + 1279, 863);
		else {
			sOrigin.x = left;
			placed = true;
		}
	}
	if (streaming && (idle || capture)) {
		fprintf(stderr, "--stream requires a display and cannot use --idle or --capture.\n");
		return 1;
	}
	if (large) {
		if (idle) {
			fprintf(stderr, "--idle has no test window to enlarge.\n");
			return 1;
		}
		sExtent.Set(799, 599);
	}
	BRect test(sOrigin, sOrigin + sExtent + BPoint(streaming ? kStreamSteps : kStep, 0));
	if (large && !placed && !peerFrame.IsValid() && !screen.Frame().Contains(test)) {
		fprintf(stderr, "Display too small for the large window and its travel.\n");
		return 77;
	}
	if (!screen.Frame().Contains(test) || (peerFrame.IsValid()
			&& (!screen.Frame().Contains(peerFrame) || peerFrame.Intersects(test)))) {
		fprintf(stderr, "Place the windows fully on screen without overlap.\n");
		return 1;
	}
	if (idle && (capture || !peerFrame.IsValid())) {
		fprintf(stderr, "--idle needs a direct peer and cannot use --capture.\n");
		return 1;
	}
	if (idle && !idle_cpu("Desktop"))
		return 1;
	Scanout output;
	if (!idle && !capture && !output.Open(screen)) {
		fprintf(stderr, "No supported display buffer mapping\n");
		return 77;
	}
	PeerWindow* peer = NULL;
	if (peerFrame.IsValid()) {
		peer = new PeerWindow(peerFrame);
		peer->Show();
	}
	bool ok;
	if (idle)
		ok = idle_cpu("Desktop with static direct window");
	else {
		TestWindow* window = new TestWindow(streaming);
		window->Show();
		ok = streaming ? stream(window, output) : measure(screen, window, output, capture);
		if (window->Lock())
			window->Quit();
	}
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
