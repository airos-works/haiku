/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#include "VulkanCompositor.h"

#include <algorithm>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <Application.h>
#include <Autolock.h>
#include <DirectWindow.h>
#include <Locker.h>
#include <Screen.h>
#include <View.h>


// Exercise the real display memory without replacing app_server or writing
// outside our direct window. Only run on an uncomposited NVK, RADV or i915 display.
class TestWindow : public BDirectWindow {
public:
	TestWindow(BRect frame)
		:
		BDirectWindow(frame, "Vulkan compositor test",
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
			|| info->device_scale < 100 || info->bits_per_pixel != 32
			|| info->pixel_format != B_RGB32 || info->drawing_bits_area < 0
			|| info->clip_list_count == 0 || info->clip_list_count > 256)
			return;
		fBounds = info->window_bounds;
		if (fBounds.right < fBounds.left || fBounds.bottom < fBounds.top)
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
		double& render, double& present)
	{
		BAutolock locker(fPlacement);
		if (!fBits || fBounds.left < 0 || fBounds.top < 0
			|| fBounds.right >= (int32)width || fBounds.bottom >= (int32)height) {
			fprintf(stderr, "Need a visible direct window on an uncomposited display\n");
			return false;
		}
		uint32 w = fBounds.right - fBounds.left + 1;
		uint32 h = fBounds.bottom - fBounds.top + 1;
		if (fPixels.size() != w * h) {
			fPixels.resize(w * h);
			for (uint32 y = 0; y < h; y++) {
				for (uint32 x = 0; x < w; x++)
					fPixels[y * w + x] = 0xff2070e0 + ((x * 160 / w) << 16)
						+ ((y * 100 / h) << 8);
			}
			printf("Direct window %ux%u device pixels\n", (unsigned)w, (unsigned)h);
		}
		bigtime_t start = system_time();
		if (!gpu.Begin(width, height, w * h)
			|| !gpu.ImportScanout(fBits, fPitch, fGeneration)) {
			fprintf(stderr, "Scanout import failed (%u x %u, pitch %u)\n",
				(unsigned)width, (unsigned)height, (unsigned)fPitch);
			return false;
		}
		VulkanCompositor::Draw d = {};
		d.x = fBounds.left;
		d.y = fBounds.top;
		d.width = d.pitch = w;
		d.height = h;
		d.color = 0xff103050;
		if (!gpu.Dispatch(d))
			return false;
		gpu.Barrier();
		d.op = VulkanCompositor::WINDOW;
		d.alpha = 160 + frame;
		if (!gpu.Surface(1, 1, fPixels.data(), w, h, w * 4, d.offset)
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
		std::vector<uint32_t> row(w);
		for (auto r : fRects) {
			for (unsigned y = r.y; y < r.y + r.height; y += 37) {
				memcpy(row.data(), fBits + y * fPitch + r.x * 4, r.width * 4);
				for (unsigned x = 0; x < r.width; x++) {
					unsigned index = (y - d.y) * w + r.x - d.x + x;
					for (int shift = 0; shift < 24; shift += 8) {
						uint32_t a = (fPixels[index] >> shift) & 255;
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
		return frame != 0 || _CheckGaps(gpu, width, height);
	}

	unsigned checked = 0;

private:
	// Force more copies than fit in a single i915 batch. The odd columns
	// must retain the first frame, including across the batch boundary.
	bool _CheckGaps(VulkanCompositor& gpu, uint32 width, uint32 height)
	{
		for (auto r : fRects) {
			if (r.width < 130)
				continue;
			const uint8* scanline = fBits + r.y * fPitch + r.x * 4;
			uint32_t before[130], after[130];
			memcpy(before, scanline, sizeof(before));
			VulkanCompositor::PresentRect stripes[65];
			for (unsigned i = 0; i < 65; i++)
				stripes[i] = {r.x + 2 * i, r.y, 1, 1};
			VulkanCompositor::Draw fill = {};
			fill.x = r.x;
			fill.y = r.y;
			fill.width = 130;
			fill.height = 1;
			fill.color = 0xffeebb44;
			if (!gpu.Begin(width, height, 0)
				|| !gpu.ImportScanout(fBits, fPitch, fGeneration)
				|| !gpu.Dispatch(fill) || !gpu.Finish(false)
				|| !gpu.Present(stripes, 65))
				return false;
			memcpy(after, scanline, sizeof(after));
			for (unsigned i = 0; i < 130; i++) {
				uint32_t expected = i % 2 ? before[i] : fill.color;
				if (((after[i] ^ expected) & 0xffffff) != 0) {
					fprintf(stderr, "Split update mismatch at column %u\n", i);
					return false;
				}
			}
			printf("PASS: 65 isolated pixels and 65 untouched gaps\n");
			return true;
		}
		fprintf(stderr, "Need 130 contiguous visible pixels\n");
		return false;
	}

	std::vector<uint32_t> fPixels;
	BLocker fPlacement;
	const uint8* fBits = NULL;
	uint32 fPitch = 0;
	uint32 fGeneration = 0;
	clipping_rect fBounds = {};
	std::vector<clipping_rect> fClips;
	std::vector<VulkanCompositor::PresentRect> fRects;
};


int
main(int argc, char** argv)
{
	BRect frame(100, 100, 899, 699);
	if (argc == 3) {
		char* end;
		long x = strtol(argv[1], &end, 10);
		if (!*argv[1] || *end || x < 0 || x > 65535)
			return 2;
		long y = strtol(argv[2], &end, 10);
		if (!*argv[2] || *end || y < 0 || y > 65535)
			return 2;
		frame.OffsetTo(x, y);
	} else if (argc != 1) {
		fprintf(stderr, "Usage: %s [left top]\n", argv[0]);
		return 2;
	}
	BApplication app("application/x-vnd.air-vulkan-compositor-scanout-test");
	VulkanCompositor gpu;
	BScreen screen;
	display_mode mode;
	accelerant_device_info device = {};
	if (!gpu.Init() || screen.GetMode(&mode) != B_OK
		|| screen.GetDeviceInfo(&device) != B_OK)
		return 77;
	printf("Testing %s (%s) at %ux%u\n", gpu.Name(), device.chipset,
		mode.virtual_width, mode.virtual_height);
	if (!(gpu.IsDiscrete() && strstr(gpu.Name(), "NVK"))
		&& !(gpu.SupportsAMDScanout() && !strcmp(device.chipset, "amdgpu"))
		&& !(gpu.SupportsIntelScanout() && !strcmp(device.chipset, "i915"))) {
		fprintf(stderr, "No supported direct display backend\n");
		return 77;
	}
	if (!screen.Frame().Contains(frame)) {
		fprintf(stderr, "Test window must fit on the desktop\n");
		return 2;
	}
	TestWindow* window = new TestWindow(frame);
	window->Show();
	snooze(350000);
	std::vector<double> renders, presents, totals;
	bool ok = true;
	for (int i = 0; i < 35; i++) {
		screen.WaitForOutputRetrace(frame, 35000);
		double render, present;
		if (!window->Frame(gpu, mode.virtual_width, mode.virtual_height,
				i, render, present)) {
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
	printf("PASS: 35 clipped frames, %u display pixels checked. "
		"Median ms over 30 samples: render %.3f, present %.3f, total %.3f, p95 %.3f\n",
		checked, renders[15], presents[15], totals[15], totals[28]);
	return 0;
}
