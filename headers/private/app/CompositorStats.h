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


// A second, optional payload. Keep the size and version of the original
// counters unchanged for older clients. A frame may contain several effects.
struct CompositorEffectStats {
	struct Frames {
		uint64 gpu = 0;
		uint64 cpu = 0;

		void Count(bool accelerated)
		{
			if (accelerated)
				gpu++;
			else
				cpu++;
		}
	};

	uint64 version = 1;
	Frames slide;
	Frames scale;
	Frames overview;
	Frames blur;
	uint64 lateGLES = 0;
	uint64 recoveredGLES = 0;
	Frames color;
};

#endif
