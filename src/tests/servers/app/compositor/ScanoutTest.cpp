/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#include "VulkanCompositor.h"

#include <algorithm>
#include <stdio.h>
#include <string.h>

#include <Application.h>
#include <Autolock.h>
#include <DirectWindow.h>
#include <Locker.h>
#include <Screen.h>
#include <View.h>


// Exercise the real display memory without replacing app_server or writing
// outside our direct window. Only run on an uncomposited nvidia_rm display.
class TestWindow : public BDirectWindow {
public:
	TestWindow()
		:
		BDirectWindow(BRect(100, 100, 899, 699), "Vulkan compositor test",
			B_TITLED_WINDOW, B_DIRECT_DEVICE_PIXELS | B_NOT_RESIZABLE
				| B_NOT_CLOSABLE | B_NOT_ZOOMABLE | B_AVOID_FOCUS)
	{
		BView* view = new BView(Bounds(), "test", B_FOLLOW_ALL, 0);
		view->SetViewColor(B_TRANSPARENT_COLOR);
		AddChild(view);
	}

	void DirectConnected(direct_buffer_info* info) override
	{
		BAutolock locker(fPlacement);
		fBits = NULL;
		fGeneration++;
		if ((info->buffer_state & B_DIRECT_MODE_MASK) == B_DIRECT_STOP
			|| info->device_scale != 100 || info->bits_per_pixel != 32
			|| info->pixel_format != B_RGB32 || info->drawing_bits_area < 0
			|| info->clip_list_count == 0 || info->clip_list_count > 256)
			return;
		fBounds = info->window_bounds;
		if (fBounds.right - fBounds.left != 799 || fBounds.bottom - fBounds.top != 599)
			return;
		fClips.assign(info->clip_list, info->clip_list + info->clip_list_count);
		fRects.clear();
		for (const clipping_rect& c : fClips) {
			if (c.left < fBounds.left || c.top < fBounds.top || c.right > fBounds.right
				|| c.bottom > fBounds.bottom || c.right < c.left || c.bottom < c.top)
				return;
			fRects.push_back({uint32_t(c.left), uint32_t(c.top),
				uint32_t(c.right - c.left + 1), uint32_t(c.bottom - c.top + 1)});
		}
		fPitch = info->bytes_per_row;
		fBits = (const uint8*)info->bits;
	}

	bool Frame(VulkanCompositor& gpu, uint32 width, uint32 height, int frame,
		const uint32_t* pixels, double& render, double& present)
	{
		BAutolock locker(fPlacement);
		if (!fBits || fBounds.left < 0 || fBounds.top < 0
			|| fBounds.right >= (int32)width || fBounds.bottom >= (int32)height) {
			fprintf(stderr, "Need a visible 800x600 direct window at 100%% scale\n");
			return false;
		}
		bigtime_t start = system_time();
		if (!gpu.Begin(width, height, 800 * 600)
			|| !gpu.ImportScanout(fBits, fPitch, fGeneration)) {
			fprintf(stderr, "Scanout import failed (%u x %u, pitch %u)\n",
				(unsigned)width, (unsigned)height, (unsigned)fPitch);
			return false;
		}
		VulkanCompositor::Draw d = {};
		d.x = fBounds.left;
		d.y = fBounds.top;
		d.width = d.pitch = 800;
		d.height = 600;
		d.color = 0xff103050;
		if (!gpu.Dispatch(d))
			return false;
		gpu.Barrier();
		d.op = VulkanCompositor::WINDOW;
		d.alpha = 160 + frame;
		if (!gpu.Surface(1, 1, pixels, 800, 600, 3200, d.offset)
			|| !gpu.Dispatch(d) || !gpu.Finish(false))
			return false;

		bigtime_t ready = system_time();
		if (!gpu.Present(fRects.data(), fRects.size()))
			return false;
		bigtime_t done = system_time();
		render = (ready - start) / 1000.0;
		present = (done - ready) / 1000.0;
		MarkDrawingBitsStale(fClips.data(), fClips.size());

		// Read only our own visible pixels, outside the timed section.
		uint32_t row[800];
		for (auto r : fRects) {
			for (unsigned y = r.y; y < r.y + r.height; y += 37) {
				memcpy(row, fBits + y * fPitch + r.x * 4, r.width * 4);
				for (unsigned x = 0; x < r.width; x++) {
					unsigned index = (y - d.y) * 800 + r.x - d.x + x;
					for (int shift = 0; shift < 24; shift += 8) {
						uint32_t a = (pixels[index] >> shift) & 255;
						uint32_t b = (d.color >> shift) & 255;
						uint32_t expected = (a * d.alpha + b * (255 - d.alpha) + 127) / 255;
						if (((row[x] >> shift) & 255) != expected) {
							fprintf(stderr, "Frame %d pixel %u,%u mismatch (%08x)\n",
								frame, x + r.x, y, row[x]);
							return false;
						}
					}
					checked++;
				}
			}
		}
		return true;
	}

	unsigned checked = 0;

private:
	BLocker fPlacement;
	const uint8* fBits = NULL;
	uint32 fPitch = 0;
	uint32 fGeneration = 0;
	clipping_rect fBounds = {};
	std::vector<clipping_rect> fClips;
	std::vector<VulkanCompositor::PresentRect> fRects;
};


int
main()
{
	BApplication app("application/x-vnd.air-vulkan-compositor-scanout-test");
	VulkanCompositor gpu;
	if (!gpu.Init() || !gpu.IsDiscrete() || !strstr(gpu.Name(), "NVK"))
		return 77;
	BScreen screen;
	BRect bounds = screen.Frame();
	printf("Testing %s at %.0fx%.0f\n", gpu.Name(), bounds.Width() + 1, bounds.Height() + 1);
	std::vector<uint32_t> image(800 * 600);
	for (unsigned y = 0; y < 600; y++) {
		for (unsigned x = 0; x < 800; x++)
			image[y * 800 + x] = 0xff2070e0 + (x / 5 << 16) + (y / 6 << 8);
	}
	TestWindow* window = new TestWindow;
	window->Show();
	snooze(350000);
	std::vector<double> renders, presents, totals;
	bool ok = true;
	for (int i = 0; i < 35; i++) {
		screen.WaitForRetrace(35000);
		double render, present;
		if (!window->Frame(gpu, bounds.IntegerWidth() + 1, bounds.IntegerHeight() + 1,
				i, image.data(), render, present)) {
			ok = false;
			break;
		}
		if (i >= 5) {
			renders.push_back(render);
			presents.push_back(present);
			totals.push_back(render + present);
		}
	}
	unsigned checked = window->checked;
	if (window->Lock())
		window->Quit();
	if (!ok)
		return 1;
	for (auto* times : {&renders, &presents, &totals})
		std::sort(times->begin(), times->end());
	printf("PASS: 35 clipped 800x600 frames, %u display pixels checked. "
		"Median ms over 30 samples: render %.3f, present %.3f, total %.3f, p95 %.3f\n",
		checked, renders[15], presents[15], totals[15], totals[28]);
	return 0;
}
