/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef COMPOSITOR_STATS_H
#define COMPOSITOR_STATS_H

#include <SupportDefs.h>


// Optional trailing payload of AS_IS_VULKAN_COMPOSITOR_ACTIVE. Counters
// describe app_server work, not the display controller's scan position.
struct CompositorStats {
	enum Reason {
		kUnavailable, kSynchronous, kEffects, kDisplay, kSize, kDirectClient,
		kBusy, kRender, kPresent, kReasonCount
	};

	uint64 version = 1;
	uint64 gpuFrames = 0;
	uint64 cpuFrames = 0;
	uint64 gpuSlides = 0;
	uint64 discarded = 0;
	uint64 overBudget = 0;
	uint64 lastMicros = 0;
	uint64 maxMicros = 0;
	uint64 totalMicros = 0;
	uint64 uploaded = 0;
	uint64 resident = 0;
	uint64 compared = 0;
	uint64 fallback[kReasonCount] = {};
};

#endif
