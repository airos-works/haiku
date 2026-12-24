/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef DIRECT_SCAN_H
#define DIRECT_SCAN_H

#include <algorithm>
#include <atomic>

#include "VulkanCompositor.h"


// The compositor holds its lock and the desktop read lock until all callers
// have finished. Each band reads the same reference surface and a disjoint range
// of live pixels. Only the compositor thread merges results and uploads.
class DirectScan {
public:
	typedef VulkanCompositor::PresentRect Rect;

	DirectScan(const VulkanCompositor& gpu, uint64_t key, const void* pixels,
		uint32_t width, uint32_t height, uint32_t pitch, Rect clip, unsigned helpers)
		:
		fGPU(&gpu),
		fKey(key),
		fPixels(pixels),
		fWidth(width),
		fHeight(height),
		fPitch(pitch),
		fClip(clip)
	{
		_Init(helpers);
	}

	DirectScan(const void* mirror, uint32_t mirrorPitch, const void* pixels,
		uint32_t pitch, Rect clip, unsigned helpers)
		:
		fMirror(mirror),
		fMirrorPitch(mirrorPitch),
		fPixels(pixels),
		fPitch(pitch),
		fClip(clip)
	{
		_Init(helpers);
	}

	unsigned Helpers() const { return fWorkers - 1; }

	void Run()
	{
		if (fBands == 1) {
			_Compare(0, fClip);
			return;
		}
		for (;;) {
			unsigned i = fNext.fetch_add(1, std::memory_order_relaxed);
			if (i >= fBands)
				return;
			Rect band = fClip;
			uint32_t top = uint64_t(fClip.height) * i / fBands;
			band.y += top;
			band.height = uint64_t(fClip.height) * (i + 1) / fBands - top;
			_Compare(i, band);
		}
	}

	bool Result(Rect& dirty) const
	{
		dirty = {};
		for (unsigned i = 0; i < fBands; i++) {
			if (!fResults[i].valid)
				return false;
			const Rect& r = fResults[i].dirty;
			if (!r.width)
				continue;
			if (!dirty.width)
				dirty = r;
			else {
				uint32_t right = std::max(dirty.x + dirty.width, r.x + r.width);
				dirty.x = std::min(dirty.x, r.x);
				dirty.width = right - dirty.x;
				dirty.height = r.y + r.height - dirty.y;
			}
		}
		return true;
	}

private:
	void _Init(unsigned helpers)
	{
		const Rect& clip = fClip;
		// Small windows and narrow clips cost less to check locally.
		const uint64_t pixelsPerWorker = 1536 * 1024;
		uint64_t workers = uint64_t(clip.width) * clip.height / pixelsPerWorker;
		workers = std::min<uint64_t>(workers, clip.height / 256);
		fWorkers = std::max<unsigned>(1, std::min<uint64_t>(workers,
			std::min(helpers, kMaxWorkers - 1) + 1));
		fBands = fWorkers > 1 ? fWorkers * 2 : 1;
	}

	void _Compare(unsigned i, Rect band)
	{
		if (fGPU) {
			fResults[i].valid = fGPU->DirectChanges(fKey, fPixels, fWidth, fHeight,
				fPitch, band, fResults[i].dirty);
		} else {
			fResults[i].dirty = VulkanCompositor::CompareRows(fMirror, fMirrorPitch,
				fPixels, fPitch, band);
			fResults[i].valid = true;
		}
	}

	static constexpr unsigned kMaxWorkers = 4;
	const VulkanCompositor* fGPU = nullptr;
	const void* fMirror = nullptr;
	uint32_t fMirrorPitch = 0;
	uint64_t fKey;
	const void* fPixels;
	uint32_t fWidth, fHeight, fPitch;
	Rect fClip;
	unsigned fWorkers, fBands;
	std::atomic<unsigned> fNext{0};
	struct {
		Rect dirty;
		bool valid;
	} fResults[kMaxWorkers * 2];
};

#endif
