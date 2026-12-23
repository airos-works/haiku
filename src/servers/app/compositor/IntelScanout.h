/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef INTEL_SCANOUT_H
#define INTEL_SCANOUT_H

#include "I915Blitter.h"
#include "VulkanCompositor.h"


// ANV and the blitter import the same private pages on an integrated GPU.
// Never register a device mapping (in particular the framebuffer) as userptr.
class IntelScanout {
public:
	~IntelScanout();
	void* Allocate(size_t size);
	void Unbind();
	bool Bind(uint32 device, uint32 width, uint32 height, uint32 pitch);
	bool Present(const VulkanCompositor::PresentRect* rects, uint32 count,
		bool& pending, uint64 timeout);

private:
	bool _Bind(uint32 device, uint32 width, uint32 height, uint32 pitch);

	area_id fArea = -1;
	void* fAddress = nullptr;
	size_t fSize = 0;
	int fFd = -1;
	uint32 fSource = 0;
	drm_haiku_scanout fTarget = {};
	I915::GemBuffer fBatch = {};
};

#endif
