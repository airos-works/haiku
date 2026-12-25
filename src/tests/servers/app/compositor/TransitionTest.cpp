/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

// Run on an unobscured composited desktop with at least two workspaces.
// Sample the finished desktop, including the animation between the endpoints.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <Application.h>
#include <Bitmap.h>
#include <InterfacePrivate.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>
#include <WindowInfo.h>

#include "DisplayBuffer.h"
#include "EffectStats.h"
#include "TransitionLimits.h"


static DisplayBuffer sDisplay;
static uint32 sStep;
static BBitmap* sCapture;
static BBitmap* sStrip;
static BBitmap* sRow;
static bool sReadFailed;
static bool sRequireGPU;
static double sSlideBudget;


// Unlike GetBitmap(), sampling the display doesn't wait for pending
// frames. Allow large buffers to settle before comparing exact counts.
static void
settle(bigtime_t delay)
{
	snooze(sDisplay.Mapped() ? 1200000 : delay);
}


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


// A screen-sharing client makes the compositor keep the drawing buffer
// current. Check the initial copy and subsequent damage independently
// of the display mapping. Stop before the interruption and Show All.
class Observer {
public:
	~Observer() { Stop(); }

	bool Start()
	{
		uint64 bytes = uint64(sDisplay.Width()) * sDisplay.Height() * 4;
		if (!bytes || bytes > kMaxTransitionPixels * 4)
			return false;
		fArea = create_area("observed desktop", &fBits, B_ANY_ADDRESS,
			(bytes + B_PAGE_SIZE - 1) & ~(size_t)(B_PAGE_SIZE - 1),
			B_NO_LOCK, B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
		if (fArea < 0)
			return false;
		BPrivate::AppServerLink link;
		link.StartMessage(AS_SCREEN_OBSERVER_START);
		int32 status;
		fActive = link.FlushWithReply(status) == B_OK && status == B_OK;
		return fActive;
	}

	bool Check(uint32 marker, int32 full) const
	{
		if (!fActive || !sDisplay.Unchanged())
			return false;
		BPrivate::AppServerLink link;
		link.StartMessage(AS_SCREEN_OBSERVER_READ);
		link.Attach<area_id>(fArea);
		link.Attach<int32>(sDisplay.Width() * 4);
		int32 status, width, height;
		if (link.FlushWithReply(status) != B_OK || status != B_OK
			|| link.Read<int32>(&width) != B_OK || link.Read<int32>(&height) != B_OK
			|| width != (int32)sDisplay.Width() || height != (int32)sDisplay.Height())
			return false;

		int32 count = 0;
		for (int32 y = 0; y < height; y += sStep) {
			const uint32* row = (const uint32*)fBits + y * width;
			for (int32 x = 0; x < width; x += sStep) {
				uint32 pixel = row[x] & 0xffffff;
				if (pixel == marker)
					count++;
				if ((pixel == marker) != (sDisplay.Pixel(x, y) == marker))
					return false;
			}
		}
		return count == full && count > 0;
	}

	bool Stop()
	{
		bool stopped = true;
		if (fActive) {
			BPrivate::AppServerLink link;
			link.StartMessage(AS_SCREEN_OBSERVER_STOP);
			int32 status;
			stopped = link.FlushWithReply(status) == B_OK && status == B_OK;
			fActive = false;
		}
		if (fArea >= 0) {
			delete_area(fArea);
			fArea = -1;
		}
		return stopped;
	}

private:
	area_id fArea = -1;
	void* fBits = NULL;
	bool fActive = false;
};


// One tiled desktop across both workspaces and one large, newly exposed
// window on return. Keep the green channel distinct from the test colors.
static BWindow*
background(BRect frame, uint32 workspaces)
{
	BRect bounds = frame.OffsetToCopy(0, 0);
	BBitmap image(bounds, B_RGB32);
	if (image.InitCheck() != B_OK)
		return NULL;
	for (int y = 0; y <= bounds.bottom; y++) {
		uint32* row = (uint32*)((uint8*)image.Bits() + y * image.BytesPerRow());
		for (int x = 0; x <= bounds.right; x++)
			row[x] = 0xff000000 | ((x / 10 + 30) % 185 << 16)
				| ((y / 8 + 50) % 200 << 8) | ((x + 3 * y) / 9 + 60) % 180;
	}
	BWindow* window = new BWindow(frame, "Backdrop", B_NO_BORDER_WINDOW_LOOK,
		B_NORMAL_WINDOW_FEEL, B_AVOID_FRONT | B_AVOID_FOCUS | B_NOT_CLOSABLE
			| B_NO_WORKSPACE_ACTIVATION, workspaces);
	BView* view = new BView(bounds, "image", B_FOLLOW_ALL, 0);
	window->AddChild(view);
	view->SetViewBitmap(&image);
	window->Show();
	return window;
}


static bool
check_gpu(CompositorEffectStats& previous, const char* name, bool slide = false)
{
	if (!sRequireGPU)
		return true;
	CompositorEffectStats current;
	if (!read_effect_stats(current))
		return false;
	auto before = slide ? previous.slide : previous.scale;
	auto after = slide ? current.slide : current.scale;
	previous = current;
	bool used = after.gpu > before.gpu && (!slide || !sSlideBudget || after.cpu == before.cpu);
	printf("%s %s frames GPU %" B_PRIu64 ", CPU %" B_PRIu64 "\n",
		used ? "PASS" : "FAIL", name, after.gpu - before.gpu, after.cpu - before.cpu);
	return used;
}


static Sample
sample(BScreen& screen, BBitmap* bitmap = sCapture)
{
	Sample result = {};
	if (sDisplay.Mapped()) {
		for (uint32 y = 0; y < sDisplay.Height(); y += sStep) {
			for (uint32 x = 0; x < sDisplay.Width(); x += sStep) {
				uint32 pixel = sDisplay.Pixel(x, y);
				if (pixel == 0xe31f2a)
					result.red++;
				if (pixel == 0x2a1fe3)
					result.blue++;
			}
		}
		return result;
	}
	// Reuse the server bitmap. Allocating, mapping and deleting it for
	// every sample can take longer than the animation on a slow guest.
	BRect bounds = bitmap->Bounds();
	if (screen.ReadBitmap(bitmap, false, &bounds) != B_OK) {
		sReadFailed = true;
		return result;
	}
	if (bitmap->ColorSpace() == B_RGB32) {
		int32 width = bitmap->Bounds().IntegerWidth() + 1;
		int32 height = bitmap->Bounds().IntegerHeight() + 1;
		for (int32 y = 0; y < height; y += 12) {
			const uint8* row = (const uint8*)bitmap->Bits() + y * bitmap->BytesPerRow();
			for (int32 x = 0; x < width; x += 12) {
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
	return result;
}


static bool
observe(BScreen& screen, const char* name, int32 full, int32 row, bool red, bool slide,
	bool expectMotion = true, bigtime_t requested = 0)
{
	int32 moving = 0;
	int32 distinct = 0;
	bigtime_t firstMotion = -1;
	Sample previous = {};
	// First paint and synchronous readback can each span several frames
	// on an emulated CPU. Use the same deadline as for live scanout.
	bigtime_t until = system_time() + 750000;
	do {
		Sample s = sample(screen, slide ? sStrip : sRow);
		if (slide ? (s.red > 0 && s.blue > 0) : (s.red > 0 && s.red < row * 9 / 10)) {
			// A screen capture can force a synchronous repaint. Only time
			// observations of the mapped display, including request setup.
			if (slide && moving == 0 && sDisplay.Mapped())
				firstMotion = system_time() - requested;
			moving++;
			if (s.red != previous.red || s.blue != previous.blue)
				distinct++;
			previous = s;
		}
		snooze(8000);
	} while (system_time() < until);
	Sample end = sample(screen);
	bool correct = red ? end.red == full && end.blue == 0
		: end.red == 0 && end.blue == (slide ? full : 0);
	if (!expectMotion) {
		printf("%s %s, endpoint only (desktop exceeds snapshot limit)\n",
			correct ? "PASS" : "FAIL", name);
		return correct;
	}
	if (firstMotion >= 0) {
		printf("%s first mixed sample at %.3f ms\n", name, firstMotion / 1000.0);
		if (sSlideBudget && firstMotion / 1000.0 > sSlideBudget) {
			fprintf(stderr, "FAIL %s exceeded the %.3f ms slide budget\n", name, sSlideBudget);
			correct = false;
		}
	}
	printf("%s %s, %" B_PRId32 " intermediate samples, %" B_PRId32
		" changes, red %" B_PRId32
		", blue %" B_PRId32 "\n", correct && moving > 0 ? "PASS" : "FAIL",
		name, moving, distinct, end.red, end.blue);
	return correct && moving > 0;
}


// Use Deskbar's actual team requests. The two windows are disjoint, so
// both colors must occupy less than their final area in the same frame.
static bool
check_show_all(BScreen& screen, BRect frame, int32 workspace)
{
	BRect left = frame;
	BRect right = frame;
	left.right = floorf((frame.left + frame.right) / 2) - 10;
	right.left = left.right + 20;
	BWindow* red = make_window(left, workspace, {227, 31, 42, 255});
	BWindow* blue = make_window(right, workspace, {42, 31, 227, 255});
	settle(350000);
	Sample full = sample(screen);
	Sample row = sDisplay.Mapped() ? full : sample(screen, sRow);

	do_minimize_team(BRect(), be_app->Team(), true);
	settle(350000);
	Sample hidden = sample(screen);
	CompositorEffectStats before;
	bool counters = !sRequireGPU || read_effect_stats(before);
	do_bring_to_front_team(BRect(), be_app->Team(), true);
	int32 together = 0;
	bigtime_t until = system_time() + 750000;
	do {
		Sample s = sample(screen, sRow);
		if (s.red > 0 && s.red < row.red * 9 / 10
			&& s.blue > 0 && s.blue < row.blue * 9 / 10)
			together++;
		snooze(5000);
	} while (system_time() < until);

	Sample end = sample(screen);
	bool success = full.red > 0 && full.blue > 0 && hidden.red == 0
		&& hidden.blue == 0 && together > 0 && end.red == full.red
		&& end.blue == full.blue;
	success &= counters && check_gpu(before, "Show All");
	printf("%s Show All, %" B_PRId32 " samples moving together, red %" B_PRId32
		"/%" B_PRId32 ", blue %" B_PRId32 "/%" B_PRId32 "\n",
		success ? "PASS" : "FAIL", together, end.red, full.red, end.blue, full.blue);
	if (red->Lock())
		red->Quit();
	if (blue->Lock())
		blue->Quit();
	return success;
}


int
main(int argc, char** argv)
{
	bool display = false, piOnly = false, vertical = false, busy = false, observeScreen = false;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--rpi-display") == 0)
			piOnly = true;
		else if (strcmp(argv[i], "--display") == 0)
			display = true;
		else if (strcmp(argv[i], "--vertical") == 0)
			vertical = true;
		else if (strcmp(argv[i], "--busy") == 0)
			busy = true;
		else if (strcmp(argv[i], "--observer") == 0)
			observeScreen = true;
		else if (strcmp(argv[i], "--require-gpu") == 0)
			sRequireGPU = true;
		else if (strcmp(argv[i], "--gpu-slide-ms") == 0 && i + 1 < argc) {
			char* end;
			sSlideBudget = strtod(argv[++i], &end);
			if (*end || !isfinite(sSlideBudget) || sSlideBudget <= 0) {
				fprintf(stderr, "Expected a positive slide budget in ms\n");
				return 1;
			}
			sRequireGPU = true;
		} else {
			fprintf(stderr, "Usage: %s [--display | --rpi-display] [--vertical] "
				"[--busy] [--observer] [--require-gpu] [--gpu-slide-ms limit]\n", argv[0]);
			return 1;
		}
	}
	if (sSlideBudget && !display && !piOnly) {
		fprintf(stderr, "--gpu-slide-ms requires a mapped display\n");
		return 1;
	}
	BApplication app("application/x-vnd.airOS-compositor-transition-test");
	if (count_workspaces() < 2)
		return 77;
	BScreen screen;
	BRect frame = screen.Frame();
	float scale = screen.DeviceScale();
	if (display || piOnly) {
		if (!sDisplay.Open(piOnly)) {
			fprintf(stderr, "Cannot sample the display buffer\n");
			return 77;
		}
		sStep = scale >= 1 ? (uint32)roundf(12 * scale) : 12;
	}
	uint64 width = (uint64)floorf((frame.Width() + 1) * scale);
	uint64 height = (uint64)floorf((frame.Height() + 1) * scale);
	bool slide = width * height <= kMaxTransitionPixels;
	CompositorEffectStats before;
	if ((sRequireGPU && (!slide || !sDisplay.Mapped() || !read_effect_stats(before)))
		|| (busy && !slide) || (observeScreen && (!slide || !sDisplay.Mapped())))
		return 77;
	frame.InsetBy(70, 80);
	// Leave room for a login notification above the pattern, without
	// reducing the area sampled or accepting partial endpoint colors.
	frame.OffsetBy(0, 64);
	if (!slide) {
		// Leave room for the decorator and shadow in the minimize snapshot.
		// Workspace snapshots still cover the entire display wall.
		frame.right = fminf(frame.right, frame.left + floorf(3200 / scale) - 1);
		frame.bottom = fminf(frame.bottom, frame.top + floorf(1800 / scale) - 1);
	}
	int32 first = current_workspace();
	int32 second = first == 0 ? 1 : 0;
	if (vertical) {
		uint32 columns, rows;
		BPrivate::get_workspaces_layout(&columns, &rows);
		if (columns == 0 || rows < 2) {
			fprintf(stderr, "Vertical slide needs two workspace rows.\n");
			return 77;
		}
		second = first < (int32)columns ? first + columns : first - columns;
	}
	if (!sDisplay.Mapped()) {
		// A whole screenshot can take more than a frame on an emulated
		// machine. Watch the boundary between the two windows along the
		// direction of travel. The endpoints still use the full desktop.
		BRect strip = screen.Frame();
		if (vertical)
			strip.left = strip.right = floorf((frame.left + frame.right) / 2);
		else
			strip.top = strip.bottom = floorf((frame.top + frame.bottom) / 2);
		sStrip = new BBitmap(strip, B_RGB32);
		// One horizontal band samples both Show All windows in the
		// same readback. Compare to the identical band at rest.
		BRect row = screen.Frame();
		row.InsetBy(0, floorf(row.Height() * 0.4f));
		sRow = new BBitmap(row, B_RGB32);
		sCapture = new BBitmap(screen.Frame(), B_RGB32);
		if (sCapture->InitCheck() != B_OK || sStrip->InitCheck() != B_OK
			|| sRow->InitCheck() != B_OK) {
			delete sCapture;
			delete sStrip;
			delete sRow;
			return 1;
		}
	}
	BWindow* wallpaper = NULL;
	BWindow* other = NULL;
	if (busy) {
		wallpaper = background(screen.Frame(), B_ALL_WORKSPACES);
		other = background(screen.Frame().InsetByCopy(60, 49), 1u << first);
		if (!wallpaper || !other) {
			if (other && other->Lock())
				other->Quit();
			if (wallpaper && wallpaper->Lock())
				wallpaper->Quit();
			delete sCapture;
			delete sStrip;
			delete sRow;
			return 1;
		}
	}
	BWindow* blue = make_window(frame, second, {42, 31, 227, 255});
	BWindow* red = make_window(frame, first, {227, 31, 42, 255});
	settle(400000);
	int32 full = sample(screen).red;
	int32 row = sDisplay.Mapped() ? full : sample(screen, sRow).red;
	Observer observer;
	bool observed = !observeScreen || (observer.Start() && observer.Check(0xe31f2a, full));
	bool success = full > 0 && (!sRequireGPU || read_effect_stats(before));
	red->Minimize(true);
	success &= observe(screen, "minimize", full, row, false, false);
	success &= check_gpu(before, "minimize");
	red->Minimize(false);
	success &= observe(screen, "restore", full, row, true, false);
	success &= check_gpu(before, "restore");
	bigtime_t requested = system_time();
	activate_workspace(second);
	success &= observe(screen, "forward", full, row, false, true, slide, requested);
	success &= check_gpu(before, "forward", true);
	if (observeScreen)
		observed &= observer.Check(0x2a1fe3, full);
	requested = system_time();
	activate_workspace(first);
	success &= observe(screen, "back", full, row, true, true, slide, requested);
	success &= check_gpu(before, "back", true);
	if (observeScreen) {
		observed &= observer.Check(0xe31f2a, full);
		observed &= observer.Stop();
		printf("%s screen observer and displayed workspace colors\n", observed ? "PASS" : "FAIL");
		success &= observed;
	}

	activate_workspace(second);
	snooze(70000);
	activate_workspace(first);
	settle(750000);
	Sample end = sample(screen);
	int32 returned = current_workspace();
	bool interrupted = returned == first && end.red == full && end.blue == 0;
	if (!interrupted) {
		fprintf(stderr, "FAIL interrupted switch, workspace %" B_PRId32 " expected %" B_PRId32
			", red %" B_PRId32 "/%" B_PRId32 ", blue %" B_PRId32 "\n", returned, first,
			end.red, full, end.blue);
	}
	success &= interrupted;
	if (red->Lock())
		red->Quit();
	if (blue->Lock())
		blue->Quit();
	if (other && other->Lock())
		other->Quit();
	if (wallpaper && wallpaper->Lock())
		wallpaper->Quit();
	printf("%s transitions including interruption\n", success ? "PASS" : "FAIL");
	success &= check_show_all(screen, frame, first);
	delete sCapture;
	delete sStrip;
	delete sRow;
	if (sReadFailed) {
		fprintf(stderr, "Could not read desktop during transition\n");
		return 1;
	}
	if (sDisplay.Mapped() && !sDisplay.Unchanged()) {
		fprintf(stderr, "Display changed during test\n");
		return 1;
	}
	return success ? 0 : 1;
}
