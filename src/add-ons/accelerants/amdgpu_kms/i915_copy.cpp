/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Copies by an Intel GPU's blitter (the BCS engine) on i915_drm, for
	app_server's flush: what device_copy.cpp does with amdgpu's SDMA engine.

	B_CREATE_FRAME_BUFFER_SOURCE, B_COPY_TO_FRAME_BUFFER: app_server draws
	into a buffer object of system memory (shmem pages, mapped here cached:
	the GPU snoops them through the LLC, or they are made snooped), and the
	blitter copies the rectangles that changed into the frame buffer with
	XY_SRC_COPY_BLT, so the CPU does not write each frame into the
	uncached scanout memory itself. Small updates are still copied by the
	CPU, for which the round trip to the GPU takes longer than the copy.

	Everything goes through i915's own ioctls on the accelerant's file:
	GEM_CREATE, GEM_MMAP_OFFSET (the mapping itself through
	DRM_HAIKU_IOCTL_MAP), and GEM_EXECBUFFER2 on the blitter with
	relocations, so it works with any GTT layout. A copy is waited for
	before its caller goes on (GEM_WAIT on the batch).

	Shadows (B_CREATE_FRAME_BUFFER_SHADOW) are not offered: on an
	integrated GPU they would live in the same memory as the back buffer. */


#include "accelerant.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "I915Blitter.h"

using namespace I915;


#define TRACE(x...) debug_printf("amdgpu_kms: i915: " x)


static const uint32 kMaxSources = 8;
static const uint64 kCpuCopyPixels = 64 * 1024;


struct Source {
	uint32		id;			// 0 when the slot is free
	GemBuffer	buffer;
	uint32		width;
	uint32		height;
	uint32		bytesPerRow;
};


static pthread_mutex_t sLock = PTHREAD_MUTEX_INITIALIZER;
static bool sInitialized;
static bool sAvailable;
static GemBuffer sBatch;
static Source sSources[kMaxSources];
static uint32 sNextSourceId = 1;


struct Locker {
	Locker() { pthread_mutex_lock(&sLock); }
	~Locker() { pthread_mutex_unlock(&sLock); }
};


//! sets up on the first use; the lock must be held
static bool
init_copies(void)
{
	if (sInitialized)
		return sAvailable;
	sInitialized = true;
	if (gInfo->isClone || !gInfo->cards[0].isI915)
		return false;
	if (getenv("I915_KMS_NO_BLITTER") != NULL)
		return false;

	int value = 0;
	drm_i915_getparam param = {};
	param.param = I915_PARAM_HAS_BLT;
	param.value = &value;
	if (Ioctl(gInfo->device, DRM_IOCTL_I915_GETPARAM, &param) != B_OK || value == 0) {
		TRACE("no blitter, the CPU copies\n");
		return false;
	}
	value = 0;
	param.param = I915_PARAM_CHIPSET_ID;
	Ioctl(gInfo->device, DRM_IOCTL_I915_GETPARAM, &param);
	int deviceId = value;

	if (CreateBuffer(gInfo->device, kBatchSize, sBatch) != B_OK) {
		TRACE("no batch buffer, the CPU copies\n");
		return false;
	}
	sAvailable = true;
	TRACE("copies by the blitter (device %#x)\n", deviceId);
	return true;
}


static Source*
find_source(uint32 id)
{
	for (uint32 i = 0; i < kMaxSources; i++) {
		if (sSources[i].id == id && id != 0)
			return &sSources[i];
	}
	return NULL;
}


/*!	Copies the rectangles from the source to the same place in the frame
	buffer; the lock is held. */
static status_t
copy_rects(const Source& source, const fill_rect_params* list, uint32 count)
{
	const Kms::Buffer& target = gInfo->cards[0].frameBuffer;
	if (target.handle == 0)
		return B_NO_INIT;
	uint32 width = min_c(source.width, target.width);
	uint32 height = min_c(source.height, target.height);
	uint32 left, top, right, bottom;

	uint64 pixels = 0;
	for (uint32 i = 0; i < count; i++) {
		if (Clip(list[i], width, height, left, top, right, bottom))
			pixels += (uint64)(right - left) * (bottom - top);
	}
	if (pixels == 0)
		return B_OK;
	if (pixels < kCpuCopyPixels && target.address != NULL) {
		for (; count > 0; list++, count--) {
			if (!Clip(*list, width, height, left, top, right, bottom))
				continue;
			size_t rowBytes = (right - left) * 4;
			for (uint32 y = top; y < bottom; y++) {
				memcpy((uint8*)target.address + y * target.pitch + left * 4,
					(uint8*)source.buffer.address + y * source.bytesPerRow
						+ left * 4, rowBytes);
			}
		}
		return B_OK;
	}

	bool pending = false;
	return Copy(gInfo->device, sBatch, source.buffer.handle,
		source.bytesPerRow, target.handle, target.pitch, width, height, list,
		count, pending);
}


status_t
i915_create_frame_buffer_source(uint16 width, uint16 height,
	color_space space, frame_buffer_source* source)
{
	if (space != B_RGB32 && space != B_RGBA32)
		return B_BAD_VALUE;
	if (width == 0 || height == 0 || width >= kMaxExtent
		|| height >= kMaxExtent)
		return B_BAD_VALUE;

	Locker _;
	if (!init_copies())
		return B_NOT_SUPPORTED;
	Source* entry = NULL;
	for (uint32 i = 0; entry == NULL && i < kMaxSources; i++) {
		if (sSources[i].id == 0)
			entry = &sSources[i];
	}
	if (entry == NULL)
		return B_NO_MEMORY;

	// rows of whole 64 byte units (the blitter wants the pitch aligned)
	uint32 bytesPerRow = ((uint32)width * 4 + 63) & ~63u;
	if (bytesPerRow >= kMaxExtent)
		return B_BAD_VALUE;
	status_t status = CreateBuffer(gInfo->device, (uint64)bytesPerRow * height,
		entry->buffer);
	if (status != B_OK)
		return status;
	entry->id = sNextSourceId++;
	if (sNextSourceId == 0)
		sNextSourceId = 1;
	entry->width = width;
	entry->height = height;
	entry->bytesPerRow = bytesPerRow;

	source->id = entry->id;
	source->bits = entry->buffer.address;
	source->bytes_per_row = bytesPerRow;
	source->width = width;
	source->height = height;
	source->space = space;
	return B_OK;
}


void
i915_delete_frame_buffer_source(uint32 id)
{
	Locker _;
	Source* source = find_source(id);
	if (source == NULL)
		return;
	// closing the handle keeps the object until the GPU is done with it
	DestroyBuffer(gInfo->device, source->buffer);
	source->id = 0;
}


status_t
i915_copy_to_frame_buffer(uint32 id, const fill_rect_params* list,
	uint32 count)
{
	Locker _;
	Source* source = sAvailable ? find_source(id) : NULL;
	if (source == NULL)
		return sAvailable ? B_BAD_VALUE : B_NOT_SUPPORTED;
	status_t status = copy_rects(*source, list, count);
	if (status != B_OK)
		TRACE("copy to the frame buffer failed: %s\n", strerror(status));
	return status;
}


//! app_server is going away (the primary accelerant only)
void
uninit_i915_copies(void)
{
	Locker _;
	if (sAvailable)
		Wait(gInfo->device, sBatch);
	for (uint32 i = 0; i < kMaxSources; i++) {
		if (sSources[i].id != 0)
			DestroyBuffer(gInfo->device, sSources[i].buffer);
		sSources[i].id = 0;
	}
	DestroyBuffer(gInfo->device, sBatch);
	sAvailable = false;
	sInitialized = false;
}


//! held while the frame buffer is replaced: no copy runs then
void
lock_i915_copies(void)
{
	pthread_mutex_lock(&sLock);
}


void
unlock_i915_copies(void)
{
	pthread_mutex_unlock(&sLock);
}
