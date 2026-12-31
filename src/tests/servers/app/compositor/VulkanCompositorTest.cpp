/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#include "BackdropBlur.h"
#include "DirectScan.h"
#include "VulkanCompositor.h"

#ifdef __HAIKU__
#	include <OS.h>
#endif
#include <pthread.h>
#include <time.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <chrono>
#include <vector>

typedef VulkanCompositor GPU;


// Fail without opening a debugger on an unattended test machine.
#define CHECK(condition) do { if (!(condition)) { \
	fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
	exit(1); \
} } while (0)


static uint32_t
blend(uint32_t pixel, uint32_t under, unsigned alpha, bool round = true)
{
	uint32_t result = under & 0xff000000;
	for (int shift = 0; shift < 24; shift += 8) {
		unsigned a = (pixel >> shift) & 255;
		unsigned b = (under >> shift) & 255;
		result |= ((a * alpha + b * (255 - alpha) + (round ? 127 : 0)) / 255) << shift;
	}
	return result;
}


typedef std::chrono::steady_clock Clock;


static double
milliseconds(Clock::time_point start)
{
	return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}


// Approximate the CPU compositor's opaque copy and uniform-alpha blend
// with eight persistent workers. Both tests omit clipping and presentation.
struct Band {
	pthread_barrier_t* barrier;
	const uint32_t* back;
	const uint32_t* window;
	uint32_t* pixels;
	int start, end;
	unsigned alpha;
};


static void*
draw_band(void* data)
{
	Band& band = *(Band*)data;
	for (;;) {
		pthread_barrier_wait(band.barrier);
		if (!band.alpha)
			return NULL;
		memcpy(band.pixels + band.start, band.back + band.start,
			(band.end - band.start) * 4);
		for (int i = band.start; i < band.end; i++) {
			uint8_t* dst = (uint8_t*)&band.pixels[i];
			const uint8_t* src = (const uint8_t*)&band.window[i];
			for (int j = 0; j < 3; j++)
				dst[j] = (src[j] * band.alpha + dst[j] * (255 - band.alpha) + 127) / 255;
		}
		pthread_barrier_wait(band.barrier);
	}
}


// Substitute a mapped buffer for the monitor. The presentation commands
// and barriers are identical, including the second descriptor binding.
class PresentationTest {
public:
	static void CheckDesktopBudget(GPU& gpu)
	{
		if (!gpu.IsV3D())
			return;
		CHECK(gpu.FitsDesktopFrame(120000, 240000));
		CHECK(!gpu.FitsDesktopFrame(1920 * 1080, 0));
		CHECK(!gpu.FitsDesktopFrame(1, 3840 * 2160));
		CHECK(gpu.Begin(400, 300, 0));
		GPU::Draw fill = {};
		fill.width = 400;
		fill.height = 300;
		CHECK(gpu.Dispatch(fill) && gpu.FitsDesktopFrame());
		gpu.Barrier();
		CHECK(gpu.Dispatch(fill) && gpu.FitsDesktopFrame());
		gpu.Barrier();
		CHECK(gpu.Dispatch(fill) && !gpu.FitsDesktopFrame());
		CHECK(gpu.Begin(400, 300, 0) && gpu.FitsDesktopFrame());
		CHECK(gpu.Dispatch(fill) && gpu.Finish());
		puts("PASS V3D desktop work limit and next-frame recovery");

		// The offscreen comparisons deliberately submit work the desktop
		// sends to CPU bands. No desktop locks are held by this process.
		gpu.fTimeout = 2000000000;
	}

#ifdef __HAIKU__
	static void BitmapCopy(GPU& gpu)
	{
		const uint32_t pitch = 1936, stride = 2048, rows = 1152;
		void* bits;
		area_id area = create_area("bitmap source", &bits, B_ANY_ADDRESS,
			pitch * rows * 4, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
		CHECK(area >= 0);
		void* view;
		area_id clone = clone_area("server bitmap", &view, B_ANY_ADDRESS,
			B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA, area);
		CHECK(clone >= 0);
		void* buffer;
		area_id window = create_area("bitmap destination", &buffer, B_ANY_ADDRESS,
			stride * rows * 4, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
		CHECK(window >= 0);
		GPU::Bitmap src = {clone, view, pitch, rows};
		GPU::Bitmap dst = {window, buffer, stride, rows};
		uint32_t* in = (uint32_t*)bits;
		uint32_t* out = (uint32_t*)buffer;
		for (uint32_t i = 0; i < pitch * rows; i++)
			in[i] = i * 0x5731247u;
		const uint32_t x = 53, y = 60;
		CHECK(!gpu.CopyBitmap(src, {0, 0, 0, 1}, dst, 0, 0));
		CHECK(!gpu.CopyBitmap(src, {UINT32_MAX, 0, 1, 1}, dst, 0, 0));
		CHECK(!gpu.CopyBitmap(src, {0, 0, 1, 1}, dst, 0, UINT32_MAX));
		CHECK(!gpu.CopyBitmap(src, {0, 0, 1, 1}, src, 0, 0));
		CHECK(!gpu.CopyBitmap(src, {0, 0, 2, 2}, dst, stride - 1, 0));
		CHECK(!gpu.CopyBitmap(src, {0, 0, 2, 2}, dst, 0, rows - 1));
		CHECK(!gpu.CopyBitmap(src, {0, rows - 1, 2, 2}, dst, 0, 0));
		CHECK(!gpu.CopyBitmap(src, {0, 0, 2, 2}, {window, buffer, stride, rows + 1}, 0, 0));
		for (uint32_t width : {256, 768, 1280, 1681, 1920}) {
			uint32_t height = width * 9 / 16;
			GPU::PresentRect rect = {7, 11, width, height};
			for (bool copy : {false, true}) {
				std::fill(out, out + stride * rows, 0x13245768u);
				double elapsed = 0, cpu = 0;
				const int count = 45;
				for (int i = -2; i < count; i++) {
					in[11 * pitch + 7] = i;
					timespec before, after;
					Clock::time_point start = Clock::now();
					clock_gettime(CLOCK_THREAD_CPUTIME_ID, &before);
					if (copy)
						CHECK(gpu.CopyBitmap(src, rect, dst, x, y));
					else {
						for (uint32_t j = 0; j < height; j++)
							memcpy(out + (y + j) * stride + x, in + (11 + j) * pitch + 7, width * 4);
					}
					clock_gettime(CLOCK_THREAD_CPUTIME_ID, &after);
					if (i >= 0) {
						elapsed += milliseconds(start);
						cpu += (after.tv_sec - before.tv_sec) * 1000.
							+ (after.tv_nsec - before.tv_nsec) / 1e6;
					}
					CHECK(out[y * stride + x] == uint32_t(i));
				}
				printf("%ux%u %s %.3f ms elapsed, %.3f ms thread CPU\n", width,
					height, copy ? "Vulkan" : "memcpy", elapsed / count, cpu / count);
				for (uint32_t j = 0; j < rows; j++) {
					for (uint32_t k = 0; k < stride; k++) {
						bool hit = k >= x && k < x + width && j >= y && j < y + height;
						CHECK(out[j * stride + k] == (hit
							? in[(11 + j - y) * pitch + 7 + k - x] : 0x13245768u));
					}
				}
			}
		}

		uint32_t slot = gpu.Share(window, buffer, stride, rows);
		CHECK(slot && gpu.Begin(1920, 1080, 0) && gpu.SharedCount() == 1);
		GPU::Draw draw = {};
		draw.op = GPU::WINDOW;
		draw.alpha = 255;
		draw.pitch = stride;
		draw.offset = y * stride + x;
		draw.width = 1920;
		draw.height = 1080;
		CHECK(gpu.Dispatch(draw, slot) && gpu.Finish() && !gpu.Uploaded());
		for (int j = 0; j < 1080; j++)
			CHECK(!memcmp(gpu.Pixels() + j * 1920, in + (11 + j) * pitch + 7, 1920 * 4));
		// The app may outlive the server bitmap. Drop only the dead
		// mapping, leaving the window and producer's original area intact.
		area_id windowClone = gpu.fShared[slot - 1].clone;
		CHECK(windowClone >= 0);
		CHECK(delete_area(clone) == B_OK);
		gpu.TrimIdle(false);
		area_info info;
		CHECK(get_area_info(area, &info) == B_OK);
		CHECK(gpu.fShared[slot - 1].clone == windowClone);
		CHECK(get_area_info(windowClone, &info) == B_OK);
		for (auto& item : gpu.fShared)
			CHECK(item.area != clone);
		CHECK(delete_area(window) == B_OK && delete_area(area) == B_OK);
		gpu.TrimIdle(false);
		CHECK(get_area_info(windowClone, &info) != B_OK);
		puts("PASS bitmap copy, clip, padding, bounds and shared composition");
	}

	// A second Vulkan device writes the window. Only inspect the compositor's
	// final output on the CPU, after both queues have completed.
	static void Shared(GPU& gpu)
	{
		const uint32_t w = 1920, h = 1080, pitch = 2048;
		const size_t size = pitch * h * 4;
		CHECK(gpu.SupportsShared());
		void* base;
		area_id area = create_area("test window", &base, B_ANY_ADDRESS, size,
			B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
		CHECK(area >= 0);
		GPU writer;
		CHECK(writer.Init() && writer.SupportsShared());
		CHECK(writer.Begin(pitch, h, 0));
		GPU::Buffer target = {};
		CHECK(writer._ImportHost(target, size / 4, base, size));
		printf("Producer imported %zu bytes\n", size);
		uint32_t slot = 0;
		for (unsigned frame = 0; frame < 4; frame++) {
			GPU::Draw fill = {};
			fill.width = pitch;
			fill.height = h;
			fill.color = 0xffa02040 + frame;
			CHECK(writer._Bind(writer.fSource, target));
			CHECK(writer.Dispatch(fill));
			writer.Barrier();
			GPU::Draw mark = fill;
			mark.x = 60;
			mark.y = 40;
			mark.width = mark.height = 32;
			mark.color = 0x80302010 + frame;
			CHECK(writer.Dispatch(mark) && writer.Finish());

			GPU::Draw draw = {};
			draw.width = w;
			draw.height = h;
			draw.alpha = 255;
			draw.pitch = pitch;
			draw.op = GPU::WINDOW;
			CHECK(!gpu.Share(area, (uint8_t*)base + 4, pitch, h));
			CHECK(!gpu.Share(area, base, pitch, h + 1));
			slot = gpu.Share(area, base, pitch, h);
			CHECK(slot);
			CHECK(gpu.Share(area, base, pitch, h) == slot);
			CHECK(gpu.Begin(w, h, 1) && gpu.SharedCount() == 1);
			draw.offset = 1 + pitch - w;
			CHECK(!gpu.Dispatch(draw, slot));
			draw.offset = 0;
			CHECK(gpu.Dispatch(draw, slot));
			gpu.Barrier();
			draw.width = draw.height = 1;
			draw.op = GPU::CORNER;
			draw.count = 1;
			uint8_t coverage = 128;
			CHECK(gpu.Table(&coverage, 1, draw.table));
			draw.offset = 40 * pitch + 60;
			CHECK(gpu.Dispatch(draw, slot));
			draw.op = GPU::PIXELS;
			draw.x = 1;
			CHECK(gpu.Dispatch(draw, slot));
			CHECK(!gpu.Uploaded());
			draw.x = 2;
			draw.pitch = 1;
			draw.op = GPU::WINDOW;
			uint32_t staged = 0xff9f3b02;
			CHECK(gpu.Surface(7, 1, &staged, 1, 1, 4, draw.offset));
			CHECK(gpu.Dispatch(draw));
			CHECK(gpu.Finish());
			for (uint32_t y = 0; y < h; y++) {
				for (uint32_t x = 0; x < w; x++) {
					uint32_t expected = fill.color;
					if (x >= 60 && x < 92 && y >= 40 && y < 72)
						expected = mark.color;
					if (y == 0 && x < 2)
						expected = blend(mark.color, fill.color, 128);
					if (y == 0 && x == 2)
						expected = staged;
					CHECK(gpu.Pixels()[y * w + x] == expected);
				}
			}
		}
		printf("PASS GPU producer, padded rows, mixed uploads, alpha, corners and bounds\n");

		GPU::Draw draw = {};
		draw.op = GPU::WINDOW;
		draw.width = w;
		draw.height = h;
		draw.alpha = 255;
		for (bool shared : {false, true, false, true}) {
			uint64_t uploaded = 0;
			double elapsed = 0, cpu = 0;
			const unsigned count = 30;
			for (unsigned i = 0; i <= count; i++) {
				GPU::Draw fill = {};
				fill.width = pitch;
				fill.height = h;
				fill.color = 0xff000000 + i;
				CHECK(writer._Bind(writer.fSource, target));
				CHECK(writer.Dispatch(fill) && writer.Finish());
				Clock::time_point start = Clock::now();
				timespec before, after;
				clock_gettime(CLOCK_THREAD_CPUTIME_ID, &before);
				slot = shared ? gpu.Share(area, base, pitch, h) : 0;
				CHECK(!shared || slot);
				CHECK(gpu.Begin(w, h, shared ? 0 : w * h));
				if (shared) {
					draw.offset = 0;
					draw.pitch = pitch;
				} else {
					CHECK(!gpu.Dispatch(draw, 1));
					draw.pitch = w;
					CHECK(gpu.Surface(8, 0, base, w, h, pitch * 4, draw.offset));
				}
				CHECK(gpu.Dispatch(draw, slot) && gpu.Finish(false));
				clock_gettime(CLOCK_THREAD_CPUTIME_ID, &after);
				if (i) {
					elapsed += milliseconds(start);
					cpu += (after.tv_sec - before.tv_sec) * 1000.
						+ (after.tv_nsec - before.tv_nsec) / 1e6;
					uploaded += gpu.Uploaded();
				}
			}
			CHECK(uploaded == (shared ? 0 : uint64_t(count) * w * h * 4));
			printf("1080p %s %.3f ms elapsed, %.3f ms thread CPU, %llu bytes/frame\n",
				shared ? "shared" : "staged", elapsed / count, cpu / count,
				(unsigned long long)(uploaded / count));
		}
		writer._Free(target);
		CHECK(delete_area(area) == B_OK);
		for (int i = 0; i < 61; i++)
			CHECK(gpu.Begin(8, 8, 0) && gpu.Finish());
		CHECK(gpu.fShared[slot - 1].clone < 0);
		printf("PASS retired shared area released\n");

		// A different colour in every slot catches descriptor updates
		// affecting earlier draws. Close each original before submission.
		const unsigned n = GPU::kMaxShared;
		uint32_t slots[n];
		uint32_t extra = 0xff002233;
		for (unsigned i = 0; i <= n; i++) {
			area = create_area("short-lived window", &base, B_ANY_ADDRESS,
				B_PAGE_SIZE, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
			CHECK(area >= 0);
			*(uint32_t*)base = 0xff990000 + i;
			slot = gpu.Share(area, base, 1, 1);
			if (i == n)
				CHECK(!slot);
			else {
				CHECK(slot);
				slots[i] = slot;
			}
			CHECK(delete_area(area) == B_OK);
		}
		CHECK(gpu.Begin(n + 1, 1, 1) && gpu.SharedCount() == n);
		draw.width = draw.height = draw.pitch = 1;
		draw.offset = 0;
		for (unsigned i = 0; i < n; i++) {
			draw.x = i;
			CHECK(gpu.Dispatch(draw, slots[i]));
		}
		draw.x = n;
		CHECK(gpu.Surface(12, 1, &extra, 1, 1, 4, draw.offset));
		CHECK(gpu.Dispatch(draw) && gpu.Finish());
		for (unsigned i = 0; i < n; i++)
			CHECK(gpu.Pixels()[i] == 0xff990000 + i);
		CHECK(gpu.Pixels()[n] == extra);
		printf("PASS shared slot limit, close before submit, resized output and fallback\n");

		area_id clones[n];
		for (unsigned i = 0; i < n; i++)
			clones[i] = gpu.fShared[slots[i] - 1].clone;
		// Simulate a pending fence only after the real fence has retired.
		gpu.fPending = true;
		gpu.TrimIdle(false);
		gpu.fPending = false;
		area_info info;
		for (area_id clone : clones)
			CHECK(get_area_info(clone, &info) == B_OK);
		gpu.TrimIdle(true);
		for (area_id clone : clones)
			CHECK(get_area_info(clone, &info) != B_OK);
		printf("PASS idle trim retired %u closed areas without another frame\n", n);
	}
#endif

	static void SourcePlan(GPU& gpu)
	{
		// A pair of surfaces fits in the minimum allocation, three do
		// not. Replace the second once the first is already referenced.
		const uint32_t width = 512, height = 768, size = width * height;
		std::vector<uint32_t> a(size, 0xffda5201), b(size, 0xff0c68a1);
		GPU::Draw draw = {};
		draw.op = GPU::WINDOW;
		draw.alpha = 255;
		draw.pitch = width;
		draw.width = width / 2;
		draw.height = height;
		uint64_t bytes = 0;
		for (int pass = 0; pass < 4; pass++) {
			uint64_t key = pass < 2 ? 12 : 13;
			if (pass == 2)
				b[width - 1] ^= 0x0000ff;
			VulkanSourcePlan plan(gpu);
			plan.Add(11, width, height);
			plan.Add(key, width, height);
			CHECK(gpu.Begin(width, height, 2 * size, false, &plan));
			CHECK(gpu.Surface(11, 1, a.data(), width, height, width * 4, draw.offset));
			draw.x = 0;
			CHECK(gpu.Dispatch(draw));
			CHECK(gpu.Surface(key, 1, b.data(), width, height, width * 4, draw.offset));
			draw.x = width / 2;
			draw.offset += width / 2;
			CHECK(gpu.Dispatch(draw) && gpu.Finish());
			CHECK(gpu.Uploaded() == (pass % 2 ? 0 : 2 * size * 4));
			if (!pass)
				bytes = gpu.ResidentBytes();
			CHECK(gpu.ResidentBytes() == bytes);
			for (uint32_t i = 0; i < size; i++)
				CHECK(gpu.Pixels()[i] == (i % width < width / 2 ? a[i] : b[i]));
		}

		// Size alone is insufficient when the entry table is full.
		draw.x = 0;
		draw.width = draw.height = draw.pitch = 1;
		CHECK(gpu.Begin(1, 1, 512));
		for (uint32_t i = 0; i < 512; i++)
			CHECK(gpu.Surface(i, 1, a.data(), 1, 1, 4, draw.offset));
		CHECK(gpu.Dispatch(draw) && gpu.Finish());
		VulkanSourcePlan plan(gpu);
		plan.Add(512, 1, 1);
		CHECK(gpu.Begin(1, 1, 1, false, &plan));
		CHECK(gpu.Surface(512, 1, b.data(), 1, 1, 4, draw.offset));
		CHECK(gpu.Dispatch(draw) && gpu.Finish() && gpu.Pixels()[0] == b[0]);
		puts("PASS planned Vulkan uploads, cache rollover, reuse and full entry table");
	}


	static void Trim(GPU& gpu)
	{
		const uint32_t width = 64, height = 32, count = width * height;
		std::vector<uint32_t> pixels(count, 0xffda5201);
		GPU::Draw draw = {};
		draw.op = GPU::WINDOW;
		draw.alpha = 255;
		draw.width = draw.pitch = width;
		draw.height = height;
		auto render = [&](uint32_t reserve) {
			CHECK(gpu.Begin(width, height, reserve));
			CHECK(gpu.Surface(91, 0, pixels.data(), width, height, width * 4, draw.offset));
			CHECK(gpu.Dispatch(draw) && gpu.Finish());
			CHECK(!memcmp(gpu.Pixels(), pixels.data(), count * 4));
		};

		// Simulate the peak allocation for a large temporary scene.
		render(3840 * 2160);
		uint32_t bytes = gpu.fSource.capacity * 4;
		CHECK(bytes > 16 * 1024 * 1024);
		auto output = gpu.Pixels();
		gpu.TrimIdle(true);
		GPU::PresentRect clip = {0, 0, width, height}, diff;
		CHECK(gpu.DirectChanges(91, pixels.data(), width, height, width * 4, clip, diff));
		CHECK(!diff.width);
		gpu.fPending = true;
		gpu.TrimIdle(false);
		gpu.fPending = false;
		CHECK(gpu.fSource.capacity * 4 == bytes);
		gpu.TrimIdle(false);
		CHECK(!gpu.fSource.handle && !gpu.fLocalSource.handle && !gpu.fUsed);
		CHECK(gpu.Pixels() == output && !memcmp(output, pixels.data(), count * 4));
		CHECK(!gpu.DirectChanges(91, pixels.data(), width, height, width * 4, clip, diff));
		pixels[23] ^= 0x1ff;
		render(count);
		CHECK(gpu.Uploaded() == count * 4);
		auto small = gpu.fSource.handle;
		gpu.TrimIdle(false);
		CHECK(small && gpu.fSource.handle == small);
		printf("PASS idle trim %u -> 0 -> %u source bytes, direct baseline and redraw\n",
			bytes, gpu.fSource.capacity * 4);
	}

	// Time the same copy into a private VRAM buffer of the requested
	// size. The benchmark does not need, or draw on, a live monitor.
	static bool Cached(const GPU& gpu) { return gpu.fSource.cached; }

	static void Offscreen(GPU& gpu, uint32_t width, uint32_t height)
	{
		CHECK(gpu._Resize(gpu.fScanout, width * height, true));
		gpu.fScanoutWidth = width;
		gpu.fScanoutHeight = height;
		gpu.fScanoutPitch = width * 4;
	}

	// Inject at API boundaries only. The real queue never sees a lost
	// device, and the fence is complete before we simulate a failed wait.
	static void CheckLoss(bool software)
	{
		for (int phase = 0; phase < 3; phase++) {
			GPU gpu;
			CHECK(gpu.Init(software));
			CHECK(gpu.Begin(8, 8, 0));
			GPU::Draw draw = {};
			draw.width = draw.height = 8;
			draw.color = 0xff345678;
			CHECK(gpu.Dispatch(draw));
			if (phase == 0) {
				gpu.fAPI.QueueSubmit = [](VkQueue, uint32_t, const VkSubmitInfo*,
					VkFence) { return VK_ERROR_DEVICE_LOST; };
				gpu.fAPI.WaitForFences = [](VkDevice, uint32_t, const VkFence*,
					VkBool32, uint64_t) { return VK_ERROR_DEVICE_LOST; };
			} else if (phase == 1) {
				static PFN_vkWaitForFences wait;
				wait = gpu.fAPI.WaitForFences;
				gpu.fAPI.WaitForFences = [](VkDevice device, uint32_t count,
					const VkFence* fences, VkBool32 all, uint64_t timeout) {
					CHECK(wait(device, count, fences, all, timeout) == VK_SUCCESS);
					return VK_ERROR_DEVICE_LOST;
				};
			} else {
				CHECK(!gpu._CheckImport(VK_ERROR_FEATURE_NOT_PRESENT));
				CHECK(!gpu.Failed());
				CHECK(!gpu._CheckImport(VK_ERROR_DEVICE_LOST));
			}
			CHECK(!gpu.Finish());
			CHECK(gpu.Failed() && gpu.DeviceLost() && gpu.CanRecover());
			CHECK(!gpu.Begin(8, 8, 0));
		}
		GPU timeout;
		timeout.fPending = true;
		CHECK(!timeout._Check(VK_TIMEOUT));
		CHECK(timeout.Failed() && timeout.Pending() && !timeout.CanRecover());
		CHECK(!timeout.CanPollFence() && !timeout.PollFence());
		printf("PASS device loss at submit, wait and import, external timeout quarantine\n");
	}

	static void CheckLateFences(bool software)
	{
		for (VkResult end : {VK_SUCCESS, VK_ERROR_DEVICE_LOST, VK_ERROR_OUT_OF_HOST_MEMORY}) {
			GPU gpu;
			CHECK(gpu.Init(software) && gpu.Begin(8, 8, 0));
			static PFN_vkWaitForFences wait;
			static int calls;
			static VkResult finalStatus;
			wait = gpu.fAPI.WaitForFences;
			calls = 0;
			finalStatus = end;
			gpu.fAPI.WaitForFences = [](VkDevice device, uint32_t count,
				const VkFence* fences, VkBool32 all, uint64_t timeout) {
				if (calls == 0) {
					CHECK(timeout > 0);
					CHECK(wait(device, count, fences, all, timeout) == VK_SUCCESS);
				} else
					CHECK(timeout == 0);
				return ++calls < 3 ? VK_TIMEOUT : finalStatus;
			};
			CHECK(!gpu.Finish() && gpu.Failed() && gpu.CanPollFence());
			CHECK(!gpu.PollFence() && gpu.Pending() && !gpu.CanRecover());
			bool complete = end != VK_ERROR_OUT_OF_HOST_MEMORY;
			CHECK(gpu.PollFence() == complete && !gpu.CanPollFence());
			CHECK(gpu.Pending() != complete && gpu.CanRecover() == complete);
			CHECK(gpu.DeviceLost() == (end == VK_ERROR_DEVICE_LOST));
			CHECK(!gpu.PollFence() && calls == 3 && !gpu.Begin(8, 8, 0));
			// The real fence completed on the first wait.
			gpu.fPending = false;
		}
		puts("PASS late Vulkan fence, confirmed loss and ambiguous wait error");
	}

	// Exercise a required allocation after warm-up, without actually
	// exhausting memory on the machine running the test.
	static void CheckMemoryPressure(bool software)
	{
		for (VkResult error : {VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY}) {
			GPU gpu;
			CHECK(gpu.Init(software));
			CHECK(!gpu._CheckImport(error) && !gpu.Failed() && !gpu.CanRecover());
			static VkResult failure;
			failure = error;
			gpu.fAPI.AllocateMemory = [](VkDevice, const VkMemoryAllocateInfo*,
				const VkAllocationCallbacks*, VkDeviceMemory*) { return failure; };
			CHECK(!gpu.Begin(32, 32, 1024 * 1024));
			CHECK(gpu.Failed() && gpu.OutOfMemory() && !gpu.DeviceLost());
			CHECK(gpu.CanRecover() && !gpu.Begin(1, 1, 0));
		}

		// An allocation error during a fence wait is ambiguous. Even a
		// confirmed lost submit must stay quarantined if its wait failed.
		for (bool lost : {false, true}) {
			GPU gpu;
			CHECK(gpu.Init(software) && gpu.Begin(8, 8, 0));
			if (lost) {
				gpu.fAPI.QueueSubmit = [](VkQueue, uint32_t, const VkSubmitInfo*,
					VkFence) { return VK_ERROR_DEVICE_LOST; };
				gpu.fAPI.WaitForFences = [](VkDevice, uint32_t, const VkFence*,
					VkBool32, uint64_t) { return VK_ERROR_OUT_OF_HOST_MEMORY; };
			} else {
				static PFN_vkWaitForFences wait;
				wait = gpu.fAPI.WaitForFences;
				gpu.fAPI.WaitForFences = [](VkDevice device, uint32_t count,
					const VkFence* fences, VkBool32 all, uint64_t timeout) {
					CHECK(wait(device, count, fences, all, timeout) == VK_SUCCESS);
					return VK_ERROR_OUT_OF_HOST_MEMORY;
				};
			}
			CHECK(!gpu.Finish() && gpu.OutOfMemory() && gpu.DeviceLost() == lost);
			CHECK(gpu.Pending() && !gpu.CanRecover());
			// No real work is outstanding in either test.
			gpu.fPending = false;
		}
		GPU unsupported;
		CHECK(!unsupported._Check(VK_ERROR_FEATURE_NOT_PRESENT) && !unsupported.CanRecover());
		puts("PASS allocation failure, optional import and unconfirmed fence recovery rules");
	}

#ifdef __HAIKU__
	// Substitute only the external allocation request. Create, bind and
	// retire real Vulkan buffers, without opening the physical display.
	static void CheckAMDImport(bool software)
	{
		GPU gpu;
		CHECK(gpu.Init(software));
		gpu._Free(gpu.fOutput);
		gpu.fUseIntel = false;
		gpu.fUseAMD = true;
		const uint32_t width = 127, height = 89, pitch = 160 * 4;
		CHECK(gpu.Begin(width, height, 0));
		static GPU::ScanoutImport layout;
		static PFN_vkAllocateMemory allocate;
		static unsigned calls;
		static VkResult result;
		layout = {(VkStructureType)1000399000, nullptr, 128, 96, pitch, 1024 * 1024};
		allocate = gpu.fAPI.AllocateMemory;
		calls = 0;
		result = VK_SUCCESS;
		gpu.fAPI.AllocateMemory = [](VkDevice device, const VkMemoryAllocateInfo* info,
			const VkAllocationCallbacks* callbacks, VkDeviceMemory* memory) {
			auto* target = (GPU::ScanoutImport*)info->pNext;
			CHECK(target && target->sType == layout.sType && !target->pNext);
			calls++;
			if (result != VK_SUCCESS)
				return result;
			*target = layout;
			VkMemoryAllocateInfo local = *info;
			local.pNext = nullptr;
			local.allocationSize = 1024 * 1024;
			return allocate(device, &local, callbacks, memory);
		};
		const void* bits = &layout;
		CHECK(gpu.ImportScanout(bits, pitch, 1));
		CHECK(gpu.ImportScanout(bits, pitch, 1) && calls == 1);
		GPU::Draw fill = {};
		fill.width = width;
		fill.height = height;
		fill.color = 0xff417acd;
		CHECK(gpu.Dispatch(fill) && gpu.Finish(false));
		gpu.fPending = true;
		CHECK(!gpu.ImportScanout(bits, pitch, 2));
		CHECK(gpu.MatchesScanout(bits, width, height, pitch, 1));
		gpu.fPending = false;
		// A retained allocation up to 125% of the aligned dimensions
		// fits. A frame from the previous generation cannot follow it.
		layout.width = 160;
		CHECK(gpu.ImportScanout(bits, pitch, 2) && calls == 2);
		GPU::PresentRect all = {0, 0, width, height};
		CHECK(!gpu.Present(&all, 1));
		layout.height++;
		CHECK(!gpu.ImportScanout(bits, pitch, 3) && !gpu.fScanout.handle);
		CHECK(!gpu.ImportScanout(bits, pitch, 3) && calls == 3);
		layout.height--;
		layout.rowPitch += 4;
		CHECK(!gpu.ImportScanout(bits, pitch, 4));
		layout.rowPitch = pitch;
		layout.size = pitch * layout.height - 1;
		CHECK(!gpu.ImportScanout(bits, pitch, 5));
		layout.size = 1024 * 1024;
		result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
		CHECK(!gpu.ImportScanout(bits, pitch, 6) && !gpu.Failed());
		result = VK_SUCCESS;
		CHECK(gpu.ImportScanout(bits, pitch, 7) && calls == 7);
		gpu.DiscardScanout();
		CHECK(gpu.ImportScanout(bits, pitch, 7) && calls == 8);
		result = VK_ERROR_DEVICE_LOST;
		CHECK(!gpu.ImportScanout(bits, pitch, 8));
		CHECK(gpu.Failed() && gpu.DeviceLost() && gpu.CanRecover());
		gpu.fAPI.AllocateMemory = allocate;
		puts("PASS simulated RADV import, retained modes, generation changes and loss");
	}
#endif

	static void Run(GPU& gpu)
	{
		const unsigned width = 127, height = 89, stride = 138;
		const uint32_t guard = 0x31415926;
		std::vector<uint32_t> image(width * height);
		for (unsigned i = 0; i < width * height; i++)
			image[i] = 0xff000000 | i;

		CHECK(gpu.Begin(width, height, image.size()));
		bool amd = gpu.fUseAMD;
		gpu.fUseAMD = true;
		CHECK(gpu._FitsScanout(width + 1, height, stride * 4, stride * height * 4));
		CHECK(!gpu._FitsScanout(width - 1, height, stride * 4, stride * height * 4));
		CHECK(!gpu._FitsScanout(width, height + 1, stride * 4, stride * height * 4));
		CHECK(!gpu._FitsScanout(stride + 1, height, stride * 4, stride * height * 4));
		CHECK(!gpu._FitsScanout(width, height, stride * 4, stride * height * 4 - 1));
		gpu.fUseAMD = false;
		CHECK(!gpu._FitsScanout(width + 1, height, stride * 4, stride * height * 4));
		gpu.fUseAMD = amd;
		CHECK(!gpu.ImportScanout(image.data(), width * 4 - 4, 1));
		CHECK(!gpu.ImportScanout(image.data(), width * 4 + 1, 1));
		CHECK(gpu._Resize(gpu.fScanout, stride * height, false));
		gpu.fScanoutBits = image.data();
		gpu.fScanoutPitch = stride * 4;
		gpu.fScanoutWidth = width;
		gpu.fScanoutHeight = height;
		gpu.fGeneration = 1;
		uint32_t* output = gpu.fScanout.data;
		std::fill(output, output + stride * height, guard);
		CHECK(gpu.MatchesScanout(image.data(), width, height, stride * 4, 1));
		CHECK(!gpu.MatchesScanout(image.data(), width, height, stride * 4, 2));
		CHECK(!gpu.MatchesScanout(output, width, height, stride * 4, 1));
		CHECK(!gpu.MatchesScanout(image.data(), width, height, width * 4, 1));
		GPU::Draw d = {};
		d.width = d.pitch = width;
		d.height = height;
		d.op = GPU::WINDOW;
		d.alpha = 255;
		CHECK(gpu.Surface(11, 1, image.data(), width, height, width * 4, d.offset));
		CHECK(gpu.Dispatch(d));
		CHECK(gpu.Finish(false));
		GPU::PresentRect invalid = {UINT32_MAX, 1, 2, 1};
		CHECK(!gpu.Present(&invalid, 1));
		GPU::PresentRect rects[] = {{2, 3, 64, 17}, {79, 12, 48, 77}};
		CHECK(gpu.Present(rects, 2));
		CHECK(!gpu.Present(rects, 2));
		for (unsigned y = 0; y < height; y++) {
			for (unsigned x = 0; x < stride; x++) {
				bool inside = (x >= 2 && x < 66 && y >= 3 && y < 20)
					|| (x >= 79 && x < width && y >= 12);
				CHECK(output[y * stride + x] == (inside ? image[y * width + x] : guard));
			}
		}
		// Reconfigure after blending but before the copy to the display.
		// A pending submission still owns the old target until its fence.
		CHECK(gpu.Begin(width, height, 0));
		d.op = GPU::FILL;
		d.color = guard;
		CHECK(gpu.Dispatch(d) && gpu.Finish(false));
		gpu.fPending = true;
		gpu.DiscardScanout();
		CHECK(gpu.MatchesScanout(image.data(), width, height, stride * 4, 1));
		gpu.fPending = false;
		gpu.DiscardScanout();
		CHECK(!gpu.MatchesScanout(image.data(), width, height, stride * 4, 1));
		CHECK(!gpu.fReadyToPresent && !gpu.fScanout.handle && !gpu.fScanoutBits);
		CHECK(!gpu.Present(rects, 2));
		printf("PASS: clipped presentation, padded stride, mode change and guards\n");
	}
};


// The output must be usable by the existing screen observer and display
// flush. Include the copy out of mapped memory. Neither path includes scanout.
static void
measure(GPU& gpu, int width, int height, bool update)
{
	const int count = width * height;
	std::vector<uint32_t> back(count), window(count), result(count), reference(count);
	for (int i = 0; i < count; i++) {
		back[i] = 0xff000000u | (i * 0x67131u);
		window[i] = i * 0x31251975u;
	}
	std::vector<double> cpu, compute, output, total, parallel, resident, displayed;
	if (gpu.IsDiscrete())
		PresentationTest::Offscreen(gpu, width, height);
	const int workers = 8;
	pthread_barrier_t barrier;
	pthread_t threads[workers];
	Band bands[workers];
	CHECK(pthread_barrier_init(&barrier, NULL, workers + 1) == 0);
	for (int n = 0; n < workers; n++) {
		bands[n] = {&barrier, back.data(), window.data(), result.data(),
			count * n / workers, count * (n + 1) / workers, 0};
		CHECK(pthread_create(&threads[n], NULL, draw_band, bands + n) == 0);
	}
	for (int i = -5; i < 30; i++) {
		unsigned alpha = 192 + (i & 1);
		// Change the whole layer outside the timed section. A single
		// column exercises sparse uploads instead (see measure_damage).
		if (update) {
			for (uint32_t& pixel : window)
				pixel ^= 0x00ffffff;
		}
		auto start = Clock::now();
		memcpy(reference.data(), back.data(), count * 4);
		for (int j = 0; j < count; j++)
			reference[j] = blend(window[j], reference[j], alpha);
		double cpuTime = milliseconds(start);
		start = Clock::now();
		for (Band& band : bands)
			band.alpha = alpha;
		pthread_barrier_wait(&barrier);
		pthread_barrier_wait(&barrier);
		double parallelTime = milliseconds(start);
		CHECK(result == reference);
		auto render = [&](bool readBack, int revision) {
			start = Clock::now();
			CHECK(gpu.Begin(width, height, count * 2));
			GPU::Draw d = {};
			d.width = d.pitch = width;
			d.height = height;
			d.alpha = 255;
			d.op = GPU::WINDOW;
			CHECK(gpu.Surface(2, 1, back.data(), width, height, width * 4, d.offset));
			CHECK(gpu.Dispatch(d));
			gpu.Barrier();
			d.alpha = alpha;
			CHECK(gpu.Surface(3, update ? revision : 1, window.data(),
				width, height, width * 4, d.offset));
			CHECK(gpu.Dispatch(d));
			CHECK(gpu.Finish(readBack));
		};
		if (gpu.IsDiscrete()) {
			if (update) {
				for (uint32_t& pixel : window)
					pixel ^= 0x0000ff00;
			}
			render(false, 20 + 2 * i);
			double ready = milliseconds(start);
			GPU::PresentRect rect = {0, 0, uint32_t(width), uint32_t(height)};
			CHECK(gpu.Present(&rect, 1));
			double total = milliseconds(start);
			if (update) {
				for (uint32_t& pixel : window)
					pixel ^= 0x0000ff00;
			}
			if (i >= 0) {
				resident.push_back(ready);
				displayed.push_back(total);
			}
		}
		render(true, 21 + 2 * i);
		double submitTime = milliseconds(start);
		memcpy(result.data(), gpu.Pixels(), count * 4);
		double duration = milliseconds(start);
		CHECK(result == reference);
		if (i >= 0) {
			CHECK(gpu.Uploaded() == (update ? uint64_t(count) * 4 : 0));
			parallel.push_back(parallelTime);
			cpu.push_back(cpuTime);
			compute.push_back(submitTime);
			output.push_back(duration - submitTime);
			total.push_back(duration);
		}
	}
	for (Band& band : bands)
		band.alpha = 0;
	pthread_barrier_wait(&barrier);
	for (pthread_t thread : threads)
		CHECK(pthread_join(thread, NULL) == 0);
	CHECK(pthread_barrier_destroy(&barrier) == 0);
	for (auto* times : {&cpu, &parallel, &compute, &output, &total, &resident, &displayed})
		std::sort(times->begin(), times->end());
	printf("%dx%d %s, 30 samples (ms): scalar reference %.3f, 8 bands %.3f, "
		"dispatch + fence %.3f, copy out %.3f, GPU total median %.3f p95 %.3f\n",
		width, height, update ? "one layer updated" : "cached", cpu[15],
		parallel[15], compute[15], output[15], total[15], total[28]);
	if (!resident.empty())
		printf("  VRAM render median %.3f ms, with offscreen presentation copy "
			"median %.3f ms p95 %.3f ms\n", resident[15], displayed[15], displayed[28]);
}


// Abandoning a partially recorded frame must never leave stale VRAM
// tagged with a new revision. Check a partial readback at nonzero y too.
static void
check_partial(GPU& gpu)
{
	GPU::Draw draw = {};
	draw.op = GPU::WINDOW;
	draw.alpha = 255;
	draw.width = draw.pitch = 3;
	draw.height = 1;
	draw.x = 1;
	draw.y = 3;
	auto matches = [&](uint64_t key, const void* pixels, uint32_t w, uint32_t h,
		uint32_t pitch) {
		GPU::PresentRect diff;
		return gpu.DirectChanges(key, pixels, w, h, pitch, {0, 0, w, h}, diff)
			&& diff.width == 0;
	};
	uint32_t row[] = {0xff312053, 0xff066242, 0xff031273};
	for (int i = 0; i < 4; i++) {
		CHECK(gpu.Begin(5, 7, 3));
		if (i == 1 || i == 3)
			row[0]++;
		CHECK(gpu.Surface(1, i == 0 ? 1 : (i == 3 ? 0 : 2), row, 3, 1, 12, draw.offset));
		CHECK(gpu.Dispatch(draw));
		if (i == 1)
			continue;
		CHECK(gpu.Finish());
		CHECK(memcmp(gpu.Pixels() + 16, row, sizeof(row)) == 0);
		CHECK(matches(1, row, 3, 1, 12) == (i == 3));
	}
	CHECK(!matches(2, row, 3, 1, 12));
	CHECK(!matches(1, row, 3, 1, 8));
	row[2]++;
	CHECK(!matches(1, row, 3, 1, 12));
	uint32_t padded[] = {1, 2, 0, 3, 4, 0};
	CHECK(gpu.Begin(5, 7, 4));
	CHECK(gpu.Surface(2, 0, padded, 2, 2, 12, draw.offset));
	CHECK(gpu.Finish());
	padded[2]++;
	CHECK(matches(2, padded, 2, 2, 12));
	padded[4]++;
	CHECK(!matches(2, padded, 2, 2, 12));
	printf("PASS: direct window changes and row padding\n");
}


// A second client write after the poll must survive the first upload.
// Check clipped polling, padded rows and a frame with an empty upload.
static void
check_direct_damage(GPU& gpu)
{
	const uint32_t width = 129, height = 157, pitch = 144;
	std::vector<uint32_t> rows(pitch * height, 0xff334455);
	GPU::PresentRect full = {0, 0, width, height}, dirty, empty = {};
	uint32_t offset;
	auto poll = [&](GPU::PresentRect clip) {
		CHECK(gpu.DirectChanges(9, rows.data(), width, height, pitch * 4, clip, dirty));
	};
	auto record = [&](const GPU::PresentRect* clip) {
		CHECK(gpu.Begin(width, height, width * height));
		CHECK(gpu.Surface(9, 0, rows.data(), width, height, pitch * 4, offset, NULL, clip));
		CHECK(gpu.Finish());
	};
	record(NULL);
	rows[24 * pitch + 12]++;
	poll({30, 0, width - 30, height});
	CHECK(!dirty.width);
	poll(full);
	CHECK(dirty.y == 24 && dirty.height == 1 && dirty.x <= 12
		&& dirty.x + dirty.width > 12 && dirty.width <= 16);
	rows[25 * pitch + 128]++;
	record(&dirty);
	poll(full);
	CHECK(dirty.y == 25 && dirty.x + dirty.width == width);
	record(&empty);
	poll(full);
	CHECK(dirty.y == 25 && dirty.x + dirty.width == width);
	record(&dirty);
	poll(full);
	CHECK(!dirty.width);
	CHECK(!gpu.DirectChanges(9, rows.data(), width, height, pitch * 4,
		{UINT32_MAX, 0, 2, 1}, dirty));
	std::fill(rows.begin(), rows.end(), 0xffee4422);
	poll(full);
	CHECK(!dirty.x && !dirty.y && dirty.width == width && dirty.height == height);
	printf("PASS: clipped direct damage, concurrent edits and dense frames\n");
}


// Reuse the same workers for every scan, as the compositor does.
class ScanWorkers {
public:
	ScanWorkers()
	{
		CHECK(pthread_barrier_init(&fBarrier, NULL, 4) == 0);
		for (pthread_t& thread : fThreads)
			CHECK(pthread_create(&thread, NULL, worker, this) == 0);
	}

	~ScanWorkers()
	{
		fScan = NULL;
		pthread_barrier_wait(&fBarrier);
		for (pthread_t& thread : fThreads)
			CHECK(pthread_join(thread, NULL) == 0);
		CHECK(pthread_barrier_destroy(&fBarrier) == 0);
	}

	void Run(DirectScan& scan)
	{
		CHECK(scan.Helpers() == 3);
		fScan = &scan;
		pthread_barrier_wait(&fBarrier);
		scan.Run();
		pthread_barrier_wait(&fBarrier);
	}

private:
	static void* worker(void* arg)
	{
		ScanWorkers& pool = *(ScanWorkers*)arg;
		for (;;) {
			pthread_barrier_wait(&pool.fBarrier);
			if (!pool.fScan)
				return NULL;
			pool.fScan->Run();
			pthread_barrier_wait(&pool.fBarrier);
		}
	}

	pthread_barrier_t fBarrier;
	pthread_t fThreads[3];
	DirectScan* fScan = NULL;
};


static void
check_scan(GPU* gpu)
{
	const uint32_t w = 3179, h = 2019, pitch = 3200;
	GPU::PresentRect clip = {3, 5, w - 7, h - 11};
	std::vector<uint32_t> src(pitch * h, 0xff223344);
	if (gpu) {
		uint32_t offset;
		CHECK(gpu->Begin(16, 16, w * h));
		CHECK(gpu->Surface(42, 0, src.data(), w, h, pitch * 4, offset));
		CHECK(gpu->Finish());
	}
	ScanWorkers pool;
	// The buffered display compares two screen layouts. Neither stride
	// needs to match the clip or the packed Vulkan source.
	const uint32_t mirrorPitch = w + 9;
	std::vector<uint32_t> mirror(mirrorPitch * h, 0xff223344);
	auto compare = [&](bool changed) {
		GPU::PresentRect r = GPU::CompareRows(mirror.data(), mirrorPitch * 4,
			src.data(), pitch * 4, clip);
		if (gpu) {
			DirectScan scan(*gpu, 42, src.data(), w, h, pitch * 4, clip, 7);
			pool.Run(scan);
			GPU::PresentRect parallel, serial;
			CHECK(scan.Result(parallel));
			CHECK(gpu->DirectChanges(42, src.data(), w, h, pitch * 4, clip, serial));
			for (const auto& result : {parallel, serial}) {
				CHECK(r.width == result.width && r.height == result.height
					&& r.x == result.x && r.y == result.y);
			}
		}
		CHECK((r.width != 0) == changed);
		DirectScan buffered(mirror.data(), mirrorPitch * 4, src.data(), pitch * 4,
			clip, 3);
		pool.Run(buffered);
		GPU::PresentRect match;
		CHECK(buffered.Result(match));
		CHECK(r.width == match.width && r.height == match.height
			&& r.x == match.x && r.y == match.y);
		return r;
	};

	mirror[clip.y * mirrorPitch + w]++; // Padding in the mirror.
	src[5 * pitch + 2]++;
	src[5 * pitch + w - 4]++;
	src[100 * pitch + w]++;
	compare(false);
	for (uint32_t i = 1; i < 8; i++)
		src[(clip.y + clip.height * i / 8) * pitch + 3 + 64 * i]++;
	GPU::PresentRect dirty = compare(true);
	CHECK(dirty.y == clip.y + clip.height / 8);
	CHECK(dirty.y + dirty.height == clip.y + clip.height * 7 / 8 + 1);
	src[5 * pitch + 3]++;
	src[(h - 7) * pitch + w - 5]++;
	dirty = compare(true);
	CHECK(dirty.x == clip.x && dirty.y == clip.y && dirty.width == clip.width
		&& dirty.height == clip.height);

	if (!gpu) {
		puts("PASS buffered scans, padded strides, unaligned clips and band boundaries");
		return;
	}
	DirectScan missing(*gpu, 43, src.data(), w, h, pitch * 4, clip, 3);
	pool.Run(missing);
	CHECK(!missing.Result(dirty));
	DirectScan small(*gpu, 42, src.data(), w, h, pitch * 4, {3, 5, 65, 1}, 7);
	CHECK(!small.Helpers());
	small.Run();
	CHECK(small.Result(dirty) && dirty.x == 3 && dirty.y == 5 && dirty.height == 1);
	printf("PASS: parallel direct scans, padded mirror, unaligned clips, "
		"band boundaries and cache miss\n");
}


static double
cpu_milliseconds()
{
	timespec t;
	CHECK(clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t) == 0);
	return t.tv_sec * 1000.0 + t.tv_nsec / 1000000.0;
}


// Two quiet Vulkan windows on a display wall or one against the drawing
// buffer on a single 4K display. Alternate order to spread clock changes
// over both cases. No drawing or retrace.
static void
measure_scan(GPU* gpu)
{
	const uint32_t w = 3600, h = 2000, pitch = gpu ? 11520 : 3840;
	std::vector<uint32_t> src(pitch * h, 0xff223344);
	std::vector<uint32_t> mirror;
	GPU::PresentRect full = {0, 0, w, h};
	if (gpu) {
		CHECK(gpu->Begin(16, 16, 2 * w * h));
		for (int j = 0; j < 2; j++) {
			uint32_t offset;
			CHECK(gpu->Surface(42 + j, 0, src.data() + j * 3840, w, h, pitch * 4, offset));
		}
		CHECK(gpu->Finish());
	} else
		mirror = src;
	ScanWorkers pool;
	std::vector<double> elapsed[2], cpu[2];
	for (int i = 0; i < 44; i++) {
		for (int pass = 0; pass < 2; pass++) {
			int parallel = (i + pass) % 2;
			double startCPU = cpu_milliseconds();
			auto start = Clock::now();
			auto run = [&](DirectScan& scan) {
				if (parallel)
					pool.Run(scan);
				else
					scan.Run();
				GPU::PresentRect result;
				CHECK(scan.Result(result) && !result.width);
			};
			if (gpu) {
				for (int j = 0; j < 2; j++) {
					DirectScan scan(*gpu, 42 + j, src.data() + j * 3840, w, h, pitch * 4,
						full, parallel ? 3 : 0);
					run(scan);
				}
			} else {
				DirectScan scan(mirror.data(), pitch * 4, src.data(), pitch * 4,
					full, parallel ? 3 : 0);
				run(scan);
			}
			double ms = milliseconds(start);
			double work = cpu_milliseconds() - startCPU;
			if (i >= 4) {
				elapsed[parallel].push_back(ms);
				cpu[parallel].push_back(work);
			}
		}
	}
	for (int i = 0; i < 2; i++) {
		std::sort(elapsed[i].begin(), elapsed[i].end());
		std::sort(cpu[i].begin(), cpu[i].end());
		printf("threads %d, %d x 3600x2000, 40 scans: median %.3f ms, p95 %.3f ms, "
			"median process CPU %.3f ms\n", i ? 4 : 1, gpu ? 2 : 1,
			(elapsed[i][19] + elapsed[i][20]) / 2, elapsed[i][37],
			(cpu[i][19] + cpu[i][20]) / 2);
	}
}


// Alternate which path runs first. Compare the same edit seen through an
// 80% opaque window. Include comparison, staging, blur and fence wait.
static void
measure_direct_damage(GPU& gpu)
{
	const uint32_t w = 1600, h = 1000;
	const GPU::PresentRect full = {0, 0, w, h};
	std::vector<uint32_t> back(w * h, 0xff336699), front(w * h, 0xcc111111);
	std::vector<double> elapsed[2];
	uint32_t reference[2][16][24];
	for (int round = 0; round < 42; round++) {
		for (int pass = 0; pass < 2; pass++) {
			bool crop = round > 0 && (pass + round) % 2;
			for (int y = 512; y < 528; y++) {
				for (int x = 800; x < 824; x++)
					back[y * w + x] ^= 0xffffff;
			}
			auto start = Clock::now();
			GPU::PresentRect clip = full, area = full;
			if (crop) {
				CHECK(gpu.DirectChanges(1, back.data(), w, h, w * 4, full, clip));
				CHECK(clip.x == 800 && clip.y == 512 && clip.width == 32 && clip.height == 16);
				area = {clip.x - 48, clip.y - 48, clip.width + 96, clip.height + 96};
			}
			CHECK(gpu.Begin(w, h, w * h * 2, true));
			GPU::Draw d = {};
			d.x = area.x;
			d.y = area.y;
			d.width = area.width;
			d.height = area.height;
			d.pitch = w;
			d.alpha = 255;
			d.op = GPU::WINDOW;
			CHECK(gpu.Surface(1, 0, back.data(), w, h, w * 4, d.offset, NULL,
				crop ? &clip : NULL));
			d.offset += area.y * w + area.x;
			CHECK(gpu.Dispatch(d));
			CHECK(gpu.Blur(area));
			d.op = GPU::PIXELS;
			CHECK(gpu.Surface(2, 1, front.data(), w, h, w * 4, d.offset));
			d.offset += area.y * w + area.x;
			CHECK(gpu.Dispatch(d));
			CHECK(gpu.Finish());
			if (round >= 4)
				elapsed[crop].push_back(milliseconds(start));
			for (int y = 0; y < 16; y++) {
				const uint32_t* row = gpu.Pixels() + (512 + y) * w + 800;
				if (!crop)
					memcpy(reference[pass][y], row, 24 * 4);
				else
					CHECK(!memcmp(reference[pass][y], row, 24 * 4));
			}
		}
	}
	for (int i = 0; i < 2; i++) {
		std::sort(elapsed[i].begin(), elapsed[i].end());
		printf("%s 24x16 edit under 1600x1000 blur, 38 frames: median %.3f ms, "
			"p95 %.3f ms\n", i ? "Cropped" : "Full", (elapsed[i][18] + elapsed[i][19]) / 2,
			elapsed[i][36]);
	}
}


// A padded framebuffer with an incomplete last cache line. Cover changes
// that span a boundary, and enough disjoint updates to exercise batching.
static void
check_sparse(GPU& gpu)
{
	const uint32_t width = 131, height = 139, pitch = 144;
	std::vector<uint32_t> pixels(pitch * height, 0xff112233);
	for (uint32_t pass = 0; pass < 5; pass++) {
		if (pass == 1)
			pixels[width - 1]++;
		if (pass == 2) {
			pixels[pitch + 15]++;
			pixels[pitch + 16]++;
		}
		if (pass == 3) {
			for (uint32_t y = 0; y < height; y += 2)
				pixels[y * pitch + (y * 11) % width]++;
		}
		if (pass == 4)
			pixels[width]++;
		CHECK(gpu.Begin(width, height, width * height));
		GPU::Draw image = {};
		image.op = GPU::WINDOW;
		image.alpha = 255;
		image.width = image.pitch = width;
		image.height = height;
		CHECK(gpu.Surface(6000, pass + 1, pixels.data(), width, height, pitch * 4,
			image.offset));
		if (PresentationTest::Cached(gpu)) {
			if (pass == 1)
				CHECK(gpu.Uploaded() == 12);
			if (pass == 2)
				CHECK(gpu.Uploaded() == 128);
			if (pass == 4)
				CHECK(gpu.Uploaded() == 0);
		}
		CHECK(gpu.Dispatch(image));
		CHECK(gpu.Finish());
		for (uint32_t y = 0; y < height; y++) {
			CHECK(!memcmp(gpu.Pixels() + y * width, pixels.data() + y * pitch, width * 4));
		}
	}
	printf("PASS: sparse uploads, cache line boundaries, disjoint rows and padding\n");
}


static void
check_resize(GPU& gpu)
{
	const uint32_t pitch = 400, height = 310;
	std::vector<uint32_t> pixels(pitch * height, 0xff776655);
	uint32_t widths[] = {330, 331, 331, 328, 332, 332, 385};
	uint32_t heights[] = {300, 300, 301, 295, 301, 301, 302};
	for (uint32_t i = 0; i < sizeof(widths) / sizeof(widths[0]); i++) {
		uint32_t w = widths[i], h = heights[i];
		GPU::PresentRect keep = {0, 0, i ? std::min(w, widths[i - 1]) : 0,
			i ? std::min(h, heights[i - 1]) : 0};
		GPU::Changes changes = {i, {}};
		if (i == 4) {
			pixels[3 * pitch + 7]++;
			changes.area = {7, 3, 1, 1};
		}
		if (i == 5) {
			pixels[9 * pitch + 5]++;
			changes.base = 1;
		}
		for (uint32_t y = 0; y < h; y++) {
			for (uint32_t x = y < keep.height ? keep.width : 0; x < w; x++)
				pixels[y * pitch + x] = 0xff000000 + i + y * pitch + x;
		}

		CHECK(gpu.Begin(pitch, height, GPU::Extent(w) * GPU::Extent(h)));
		GPU::Draw d = {};
		d.op = GPU::WINDOW;
		d.width = w;
		d.height = h;
		d.pitch = GPU::Extent(w);
		d.alpha = 255;
		CHECK(gpu.Surface(6556, i + 1, pixels.data(), w, h, pitch * 4, d.offset,
			&changes, nullptr, &keep));
		if (i == 1 || i == 2)
			CHECK(gpu.Uploaded() == (i == 1 ? h : w) * 4);
		if (i == 3)
			CHECK(gpu.Uploaded() == 0);
		CHECK(gpu.Dispatch(d));
		CHECK(gpu.Finish());
		for (uint32_t y = 0; y < h; y++)
			CHECK(!memcmp(gpu.Pixels() + y * pitch, pixels.data() + y * pitch, w * 4));
	}
	printf("PASS: retained Vulkan resize, sparse strips, edits and stale history\n");
}


static void
check_changes(GPU& gpu)
{
	const uint32_t width = 113, height = 41, pitch = 128;
	std::vector<uint32_t> pixels(pitch * height, 0xff776655);
	for (uint32_t pass = 0; pass < 6; pass++) {
		GPU::Changes changes = {pass, {17, 2, 1, 20}};
		// A miss, stale base, invalid bounds and direct writes must each
		// fall back to checking the entire image, including the last row.
		if (pass == 2)
			changes.base = 1;
		if (pass == 3)
			changes.area.x = UINT32_MAX;
		if (pass == 4)
			changes.area = {17, 2, 37, 20};
		if (pass != 1 && pass != 4)
			pixels[pitch * (height - 1) + width - 1]++;
		for (uint32_t y = 2; y < 22; y++)
			pixels[y * pitch + (pass == 4 ? 49 : 17)]++;
		CHECK(gpu.Begin(width, height, width * height));
		GPU::Draw d = {};
		d.op = GPU::WINDOW;
		d.width = d.pitch = width;
		d.height = height;
		d.alpha = 255;
		CHECK(gpu.Surface(6555, pass == 5 ? 0 : pass + 1, pixels.data(),
			width, height, pitch * 4, d.offset, &changes));
		if (pass == 1)
			CHECK(gpu.Uploaded() == 80);
		CHECK(gpu.Dispatch(d));
		CHECK(gpu.Finish());
		for (uint32_t y = 0; y < height; y++)
			CHECK(!memcmp(gpu.Pixels() + y * width, pixels.data() + y * pitch, width * 4));
	}
	printf("PASS: window changes, stale revisions, direct writes and bounds\n");
}


static void
measure_damage(GPU& gpu, bool tracked)
{
	const uint32_t width = 1920, height = 1280;
	std::vector<uint32_t> pixels(width * height, 0xffaabbcc);
	std::vector<double> comparison;
	uint64_t uploaded = 0;
	for (uint32_t pass = 0; pass < 25; pass++) {
		uint32_t x = (pass * 53) % width;
		for (uint32_t y = 500; y < 520; y++)
			pixels[width * y + x]++;
		// The previous benchmark left another full image in the cache.
		CHECK(gpu.Begin(width, height, 2 * width * height));
		uint32_t offset;
		auto start = Clock::now();
		GPU::Changes changes = {pass, {x, 500, 1, 20}};
		CHECK(gpu.Surface(tracked ? 7001 : 7000, pass + 1, pixels.data(), width,
			height, width * 4, offset, tracked ? &changes : nullptr));
		if (pass > 3) {
			comparison.push_back(milliseconds(start));
			uploaded += gpu.Uploaded();
		}
		CHECK(gpu.Finish(false));
	}
	std::sort(comparison.begin(), comparison.end());
	printf("1920x1280, 1x20 edit (%s): median comparison and staging %.6f ms, "
		"average %llu bytes uploaded\n", tracked ? "tracked" : "full",
		comparison[comparison.size() / 2],
		(unsigned long long)(uploaded / comparison.size()));
}


static void
check_scale(GPU& gpu)
{
	// Magnify a subrectangle surrounded by bright green guard pixels.
	uint32_t src[] = {0xff00ff00, 0xff000000, 0xff0000ff, 0xff00ff00,
		0xff00ff00, 0xffff0000, 0xffff00ff, 0xff00ff00};
	for (int pass = 0; pass < 3; pass++) {
		CHECK(gpu.Begin(9, 7, 8));
		GPU::Draw d = {};
		d.width = 9;
		d.height = 7;
		d.color = 0xffabcdef;
		CHECK(gpu.Dispatch(d));
		gpu.Barrier();
		d.op = GPU::SCALE;
		d.x = 1;
		d.y = 2;
		d.width = pass == 1 ? 1 : 5;
		d.height = pass == 1 ? 1 : 3;
		d.pitch = 4;
		d.table = d.count = 2;
		d.alpha = 255;
		CHECK(gpu.Surface(50, pass + 1, src, 4, 2, 16, d.offset));
		if (pass && PresentationTest::Cached(gpu))
			CHECK(gpu.Uploaded() == (pass == 1 ? 0 : 16));
		d.offset++;
		GPU::Draw invalid = d;
		invalid.count = 3;
		CHECK(!gpu.Dispatch(invalid));
		invalid.count = 0;
		CHECK(!gpu.Dispatch(invalid));
		CHECK(gpu.Dispatch(d));
		CHECK(gpu.Finish());
		CHECK(gpu.Pixels()[18] == d.color && gpu.Pixels()[24] == d.color);
		for (unsigned y = 0; y < d.height; y++) {
			for (unsigned x = 0; x < d.width; x++) {
				uint32_t pixel = gpu.Pixels()[(y + 2) * 9 + x + 1];
				int blue = pass == 1 ? 128 : std::min(255, std::max(0, int(x) * 102 - 76));
				int red = pass == 1 ? 128 : std::min(255, int(y) * 128);
				CHECK(abs(int(pixel & 255) - blue) <= 1 && (pixel & 0xff00) == 0);
				CHECK(abs(int((pixel >> 16) & 255) - red) <= 1);
			}
		}
		if (pass == 1)
			src[7] = 0xffffffff;
	}
	printf("PASS: scaled crops, bilinear filtering, bounds and row uploads\n");
}


static void
check_transitions(GPU& gpu)
{
	// The two workspace strips meet at x=5. Shrink a uniform window
	// across that seam with partial opacity, as on the way into Deskbar.
	const uint32_t incoming = 0xff124473;
	const uint32_t window = 0xffe4a732;
	uint32_t outgoing[9 * 5];
	uint32_t pixels[6 * 4];
	for (int i = 0; i < 45; i++)
		outgoing[i] = 0xff123000 + i;
	std::fill(pixels, pixels + 24, window);
	CHECK(gpu.Begin(9, 5, 45 + 24));
	GPU::Draw strip = {};
	strip.op = GPU::FILL;
	strip.x = 5;
	strip.width = 4;
	strip.height = 5;
	strip.color = incoming;
	CHECK(gpu.Dispatch(strip));
	strip.op = GPU::WINDOW;
	strip.alpha = 255;
	strip.pitch = 9;
	strip.x = 0;
	strip.width = 5;
	CHECK(gpu.Surface(UINT64_MAX - 1, 1, outgoing, 9, 5, 36, strip.offset));
	strip.offset += 4;
	CHECK(gpu.Dispatch(strip));
	gpu.Barrier();

	GPU::Draw zoom = {};
	zoom.op = GPU::SCALE;
	zoom.x = 3;
	zoom.y = 1;
	zoom.width = 4;
	zoom.height = 3;
	zoom.table = zoom.pitch = 6;
	zoom.count = 4;
	zoom.alpha = 128;
	CHECK(gpu.Surface(72, 1, pixels, 6, 4, 24, zoom.offset));
	CHECK(gpu.Dispatch(zoom));
	gpu.Barrier();

	// Overview draws the same surface again over the dimmed source.
	// Its smaller copy overlaps the original and reaches the output edge.
	GPU::Draw thumbnail = zoom;
	thumbnail.x = 6;
	thumbnail.y = 3;
	thumbnail.width = 3;
	thumbnail.height = 2;
	thumbnail.alpha = 232;
	uint64_t uploaded = gpu.Uploaded();
	CHECK(gpu.Surface(72, 1, pixels, 6, 4, 24, thumbnail.offset));
	CHECK(thumbnail.offset == zoom.offset && gpu.Uploaded() == uploaded);
	CHECK(gpu.Dispatch(thumbnail));
	CHECK(gpu.Finish());
	for (int y = 0; y < 5; y++) {
		for (int x = 0; x < 9; x++) {
			uint32_t expected = x < 5 ? outgoing[y * 9 + 4 + x] : incoming;
			if (x >= 3 && x < 7 && y >= 1 && y < 4)
				expected = blend(window, expected, 128);
			if (x >= 6 && y >= 3)
				expected = blend(window, expected, 232);
			CHECK(gpu.Pixels()[y * 9 + x] == expected);
		}
	}
	printf("PASS: translated workspace strips, translucent scaling and drag preview\n");
}


// Time the extra passes separately from display presentation. Alternate
// cached image draws with and without the backdrop to limit clock bias.
static void
measure_blur(GPU& gpu)
{
	const int width = 1920, height = 1280;
	std::vector<uint32_t> src(width * height);
	for (size_t i = 0; i < src.size(); i++)
		src[i] = 0xff000000u | (0x369dea0fu * i);
	std::vector<double> times[2];
	for (int i = 0; i < 26; i++) {
		auto start = Clock::now();
		CHECK(gpu.Begin(width, height, src.size(), true));
		GPU::Draw image = {};
		image.op = GPU::WINDOW;
		image.alpha = 255;
		image.width = image.pitch = width;
		image.height = height;
		CHECK(gpu.Surface(5000, 1, src.data(), width, height, width * 4, image.offset));
		CHECK(gpu.Dispatch(image));
		if (i % 2)
			CHECK(gpu.Blur());
		CHECK(gpu.Finish(false));
		if (i >= 4)
			times[i % 2].push_back(milliseconds(start));
	}
	for (auto& series : times)
		std::sort(series.begin(), series.end());
	printf("1920x1280 cached draw, median of 11: %.2f ms, with blur %.2f ms\n",
		times[0][5], times[1][5]);
}


static void
check_blur(GPU& gpu)
{
	for (int width : {1, 7, 29, 813, 1920}) {
		int height = width == 1920 ? 1280 : width / 2 + 1;
		int pitch = width + 11;
		std::vector<uint32_t> src(height * pitch, 0xdeadbeef);
		for (int y = 0; y < height; y++) {
			for (int x = 0; x < width; x++)
				src[y * pitch + x] = 0xff000000u | (0x369dea0fu * (y * width + x));
		}
		CHECK(gpu.Begin(width, height, src.size()));
		CHECK(!gpu.Blur());
		CHECK(gpu.Begin(width, height, src.size(), true));
		GPU::Draw image = {};
		image.op = GPU::WINDOW;
		image.alpha = 255;
		image.width = image.pitch = width;
		image.height = height;
		CHECK(gpu.Surface(2000 + width, 1, src.data(), width, height, pitch * 4,
			image.offset));
		CHECK(gpu.Dispatch(image));
		CHECK(!gpu.Blur({1, 0, (uint32_t)width, 1}));
		CHECK(!gpu.Blur({0, UINT32_MAX, 1, 1}));
		CHECK(!gpu.Blur({0, 0, 0, 1}));
		int inset = width == 813 ? 13 : 0;
		CHECK(gpu.Blur({(uint32_t)inset, (uint32_t)inset,
			(uint32_t)(width - 2 * inset), (uint32_t)(height - 2 * inset)}));
		// A foreground drawn after the blur should remain sharp.
		GPU::Draw panel = {};
		panel.op = GPU::FILL;
		panel.color = 0xffffce43;
		panel.x = width / 2;
		panel.y = height / 2;
		panel.width = panel.height = 1;
		CHECK(gpu.Dispatch(panel));
		CHECK(gpu.Finish());
		std::vector<uint32_t> original;
		if (inset != 0)
			original = src;
		CHECK(BackdropBlur::Apply(src.data() + inset * (pitch + 1), width - 2 * inset,
			height - 2 * inset, pitch * 4));
		src[panel.y * pitch + panel.x] = panel.color;
		for (int y = 0; y < height; y++) {
			CHECK(memcmp(src.data() + y * pitch, gpu.Pixels() + y * width,
				width * 4) == 0);
			for (int x = width; x < pitch; x++)
				CHECK(src[y * pitch + x] == 0xdeadbeef);
		}

		if (inset != 0) {
			// A cropped render with a three-tile margin must give the
			// same interior pixels as filtering the entire glass surface.
			CHECK(gpu.Begin(width, height, src.size(), true));
			CHECK(gpu.Surface(2000 + width, 1, original.data(), width, height,
				pitch * 4, image.offset));
			CHECK(gpu.Dispatch(image));
			const uint32_t left = inset + 16;
			const uint32_t top = inset + 24;
			CHECK(gpu.Blur({left, top, 144, 128}));
			CHECK(gpu.Finish());
			for (uint32_t y = top + 24; y < top + 128 - 24; y++) {
				CHECK(memcmp(src.data() + y * pitch + left + 24,
					gpu.Pixels() + y * width + left + 24, (144 - 48) * 4) == 0);
			}
		}
	}
	printf("PASS: backdrop blur matches CPU, partial tiles, padding and sharp overlay\n");
}


// Exercise the source budget for a three-panel workspace transition.
// Draw distinct left and right strips so an offset or stride error shows.
static void
check_color_transform(GPU& gpu)
{
	uint32_t pixels[19 * 7];
	for (unsigned i = 0; i < 19 * 7; i++)
		pixels[i] = i * 0x735921afu;
	const uint32_t background = 0xff2553ab;
	for (int mode = 0; mode < 4; mode++) {
		CHECK(gpu.Begin(17, 7, 17 * 7));
		GPU::Draw op = {};
		op.width = 17;
		op.height = 7;
		op.color = background;
		CHECK(gpu.Dispatch(op));
		gpu.Barrier();
		CHECK(gpu.Surface(478, 1, pixels, 17, 7, 19 * 4, op.offset));
		op.pitch = 17;
		op.op = mode == 2 ? GPU::PIXELS : GPU::WINDOW;
		op.alpha = mode ? 193 : 255;
		if (mode == 3) {
			op.op = GPU::SCALE;
			op.table = 17;
			op.count = 7;
		}
		// Invert blue into red, halve green, double red into blue.
		op.transform = {{{0, 0, -4096, 255 * 4096}, {0, 2048, 0, 0},
			{8192, 0, 0, 0}}, 1};
		CHECK(gpu.Dispatch(op));
		CHECK(gpu.Finish());
		for (int y = 0; y < 7; y++) {
			for (int x = 0; x < 17; x++) {
				uint32_t p = pixels[y * 19 + x];
				uint32_t expected = (p & 0xff000000) | ((255 - (p & 255)) << 16)
					| (((((p >> 8) & 255) + 1) / 2) << 8)
					| std::min(255u, 2 * ((p >> 16) & 255));
				CHECK(op.transform.Apply(p) == expected);
				if (mode)
					expected = blend(expected, background, mode == 2 ? 193 * (p >> 24) / 255 : 193);
				CHECK(gpu.Pixels()[y * 17 + x] == expected);
			}
		}
	}
	printf("PASS: color matrices, padded rows, opacity and per-pixel alpha\n");
}


static void
check_wide(GPU& gpu)
{
	const uint32_t width = 11519, height = 2160, seam = 3840;
	const uint32_t area = width * height;
	CHECK(gpu.Begin(width, height, 2 * area, true));
	std::vector<uint32_t> pixels(area);
	GPU::Draw draw = {};
	draw.op = GPU::WINDOW;
	draw.pitch = width;
	draw.height = height;
	draw.alpha = 255;
	for (uint32_t side = 0; side < 2; side++) {
		for (uint32_t i = 0; i < area; i++)
			pixels[i] = 0xff000000 | ((i ^ (side << 22)) & 0xffffff);
		CHECK(gpu.Surface(8000 + side, 1, pixels.data(), width, height, width * 4,
			draw.offset));
		draw.x = side ? seam : 0;
		draw.width = side ? width - seam : seam;
		draw.offset += draw.x;
		CHECK(gpu.Dispatch(draw));
	}
	CHECK(gpu.Finish());
	for (uint32_t i = 0; i < area; i++) {
		uint32_t side = i % width >= seam;
		CHECK(gpu.Pixels()[i] == (0xff000000 | ((i ^ (side << 22)) & 0xffffff)));
	}
	CHECK(!gpu.Begin(width, height, 3 * uint64_t(area)));
	printf("PASS: two 11519x2160 workspace surfaces and the source limit\n");
}


int
main(int argc, char** argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	if (argc == 2 && strcmp(argv[1], "--mirror-bench") == 0) {
		check_scan(NULL);
		measure_scan(NULL);
		return 0;
	}
	GPU gpu;
	if (!gpu.Init(argc == 2 && strcmp(argv[1], "--software") == 0)) {
		fprintf(stderr, "No eligible Vulkan device\n");
		return 77;
	}
	printf("Vulkan device: %s\n", gpu.Name());
	PresentationTest::CheckDesktopBudget(gpu);
#ifdef __HAIKU__
	if (argc == 2 && strcmp(argv[1], "--bitmap") == 0) {
		if (!gpu.SupportsShared())
			return 77;
		PresentationTest::BitmapCopy(gpu);
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--shared") == 0) {
		PresentationTest::Shared(gpu);
		return 0;
	}
#endif
	if (argc == 2 && strcmp(argv[1], "--scan-bench") == 0) {
		measure_scan(&gpu);
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--direct-bench") == 0) {
		measure_direct_damage(gpu);
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--wide") == 0) {
		check_wide(gpu);
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--blur-bench") == 0) {
		measure_blur(gpu);
		measure_damage(gpu, false);
		measure_damage(gpu, true);
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "--bench") == 0) {
		// Repeat cached layers after the upload workload. Device clock
		// changes can otherwise hide much of the benefit of caching.
		for (bool update : {false, true, false}) {
			measure(gpu, 800, 600, update);
			measure(gpu, 1920, 1080, update);
			measure(gpu, 3840, 2160, update);
		}
		return 0;
	}
	PresentationTest::CheckLoss(argc == 2 && strcmp(argv[1], "--software") == 0);
	PresentationTest::CheckLateFences(argc == 2 && strcmp(argv[1], "--software") == 0);
	PresentationTest::CheckMemoryPressure(argc == 2 && strcmp(argv[1], "--software") == 0);
#ifdef __HAIKU__
	PresentationTest::CheckAMDImport(argc == 2 && strcmp(argv[1], "--software") == 0);
#endif
	PresentationTest::Run(gpu);
	PresentationTest::Trim(gpu);
	check_color_transform(gpu);
	PresentationTest::SourcePlan(gpu);
	check_partial(gpu);
	check_direct_damage(gpu);
	check_sparse(gpu);
	check_changes(gpu);
	check_resize(gpu);
	check_scale(gpu);
	check_transitions(gpu);
	check_blur(gpu);
	const int width = 813, height = 517, pitch = width + 11;
	std::vector<uint32_t> pixels(pitch * height);
	for (size_t i = 0; i < pixels.size(); i++)
		pixels[i] = 0x369dea0fU * (i + 1);

	CHECK(!gpu.Begin(65536, 65536, 0));
	CHECK(!gpu.Begin(width, height, UINT64_MAX));
	uint8_t mask[] = {0, 32, 89, 255};
	uint8_t profile[31];
	for (int i = 0; i < 31; i++)
		profile[i] = i * 8;

	const int frames = 24;
	uint64_t uploaded = 0;
	auto start = std::chrono::steady_clock::now();
	for (int frame = 0; frame < frames; frame++) {
		if (frame == 8)
			pixels[31] ^= 0xdeadbeef;
		CHECK(gpu.Begin(width, height, width * height));
		GPU::Draw op = {};
		op.width = width;
		op.height = height;
		op.color = 0xff21a436;
		CHECK(gpu.Dispatch(op));
		gpu.Barrier();
		CHECK(gpu.Surface(1, frame < 8 ? 1 : 2, pixels.data(), width, height,
			pitch * 4, op.offset));
		uint64_t changed = PresentationTest::Cached(gpu) ? 64 : width * height * 4;
		CHECK(gpu.Uploaded() == (frame == 0 ? width * height * 4 : frame == 8 ? changed : 0));
		uploaded += gpu.Uploaded();
		op.op = GPU::WINDOW;
		op.alpha = frame % 2 ? 255 : (frame % 4 ? 217 : 192);
		op.pitch = width;
		op.x = frame;
		CHECK(frame == 0 || !gpu.Dispatch(op));
		op.width -= frame;
		CHECK(gpu.Dispatch(op));
		gpu.Barrier();
		GPU::Draw clear = op;
		clear.op = GPU::PIXELS;
		clear.height = 64;
		clear.alpha = 217;
		CHECK(gpu.Dispatch(clear));
		gpu.Barrier();

		GPU::Draw edge = op;
		edge.op = GPU::CORNER;
		edge.width = edge.height = edge.count = 2;
		edge.cornerX = frame;
		edge.flip = frame % 4;
		CHECK(gpu.Table(mask, 4, edge.table));
		CHECK(gpu.Dispatch(edge));
		gpu.Barrier();

		GPU::Draw shadow = {};
		shadow.op = frame % 2 ? GPU::GLOW : GPU::SHADOW;
		shadow.color = frame % 2 ? 0xffcadacf : 0;
		shadow.x = 50;
		shadow.y = 20;
		shadow.width = shadow.height = 5;
		shadow.count = 1;
		shadow.alpha = 96;
		CHECK(gpu.Table(profile, 31, shadow.profile));
		CHECK(gpu.Rect(51, 21, 80, 65, shadow.table));
		CHECK(gpu.Dispatch(shadow));
		CHECK(gpu.Finish());

		for (int y = 0; y < height; y++) {
			for (int x = 0; x < width; x++) {
				uint32_t expected = op.color;
				if (x >= frame) {
					int column = x - frame;
					uint32_t pixel = pixels[y * pitch + column];
					expected = op.alpha == 255 ? pixel : blend(pixel, expected, op.alpha);
					if (y < 64)
						expected = blend(pixel, expected, (pixel >> 24) * clear.alpha / 255);
					if (column < 2 && y < 2) {
						unsigned index = (y * 2 + column) ^ edge.flip;
						expected = blend(pixel, expected, mask[index] * edge.alpha / 255);
					}
					if (x >= 50 && x < 55 && y >= 20 && y < 25) {
						unsigned a = profile[x - 51 + 15] * profile[y - 21 + 15] / 255;
						expected = blend(shadow.color, expected, a * shadow.alpha / 255,
							shadow.op == GPU::GLOW);
					}
				}
				if (gpu.Pixels()[y * width + x] != expected) {
					fprintf(stderr, "frame %d (%d, %d): %08x expected %08x\n",
						frame, x, y, gpu.Pixels()[y * width + x], expected);
					return 1;
				}
			}
		}
	}
	double elapsed = std::chrono::duration<double, std::milli>(
		std::chrono::steady_clock::now() - start).count();
	printf("PASS: %d frames, %d pixels checked, %llu bytes uploaded, %.1f ms including reference\n",
		frames, frames * width * height, (unsigned long long)uploaded, elapsed);
	check_scan(&gpu);
	return 0;
}
