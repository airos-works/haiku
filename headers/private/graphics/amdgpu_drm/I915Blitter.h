/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#ifndef I915_BLITTER_H
#define I915_BLITTER_H

#include <Accelerant.h>
#include <OS.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>

#ifndef __packed
#	define __packed __attribute__((packed))
#	define I915_UNDEF_PACKED
#endif
#include "i915_drm.h"
#ifdef I915_UNDEF_PACKED
#	undef __packed
#	undef I915_UNDEF_PACKED
#endif
#include "drm_haiku.h"


// Shared by the KMS accelerant and the Vulkan compositor. All three GEM
// handles must belong to the same DRM file.
namespace I915 {


// XY_SRC_COPY_BLT for Gen 8 and later (64-bit addresses: 10 dwords)
static const uint32 kXySrcCopyBlt = (2u << 29) | (0x53u << 22) | (3u << 20)
	| (10 - 2);
static const uint32 kRopCopy = 0xccu << 16;
static const uint32 kDepth32 = 3u << 24;
static const uint32 kMiBatchBufferEnd = 0x0au << 23;

static const uint32 kBatchSize = B_PAGE_SIZE * 4;
static const uint32 kCopiesPerBatch = 64;
	// two relocations each
static const uint32 kMaxExtent = 1 << 15;
	// the blitter's coordinates and pitch are 16 bits, signed
static const int64 kCopyTimeout = 1000000000LL;


struct GemBuffer {
	uint32	handle;
	uint64	size;
	void*	address;
	area_id	area;
};


inline status_t
Ioctl(int fd, unsigned long request, void* argument)
{
	while (ioctl(fd, request, argument, 0) != 0) {
		if (errno != EINTR && errno != EAGAIN)
			return errno;
	}
	return B_OK;
}


inline void
DestroyBuffer(int fd, GemBuffer& buffer)
{
	if (buffer.address != NULL) {
		drm_haiku_unmap unmap = {};
		unmap.address = (addr_t)buffer.address;
		Ioctl(fd, DRM_HAIKU_IOCTL_UNMAP, &unmap);
	}
	if (buffer.handle != 0) {
		drm_gem_close close = {};
		close.handle = buffer.handle;
		Ioctl(fd, DRM_IOCTL_GEM_CLOSE, &close);
	}
	memset(&buffer, 0, sizeof(buffer));
}


/*!	A buffer object of system memory, mapped cached for this team (and
	cloneable, as renderers import app_server's back buffer). */
inline status_t
CreateBuffer(int fd, uint64 size, GemBuffer& buffer)
{
	memset(&buffer, 0, sizeof(buffer));
	size = (size + B_PAGE_SIZE - 1) & ~(uint64)(B_PAGE_SIZE - 1);

	drm_i915_gem_create create = {};
	create.size = size;
	status_t status = Ioctl(fd, DRM_IOCTL_I915_GEM_CREATE, &create);
	if (status != B_OK)
		return status;
	buffer.handle = create.handle;
	buffer.size = create.size;

	// snooped by the GPU (on GPUs with an LLC it already is)
	drm_i915_gem_caching caching = {};
	caching.handle = buffer.handle;
	caching.caching = I915_CACHING_CACHED;
	Ioctl(fd, DRM_IOCTL_I915_GEM_SET_CACHING, &caching);

	drm_i915_gem_mmap_offset offset = {};
	offset.handle = buffer.handle;
	offset.flags = I915_MMAP_OFFSET_WB;
	status = Ioctl(fd, DRM_IOCTL_I915_GEM_MMAP_OFFSET, &offset);
	if (status != B_OK) {
		DestroyBuffer(fd, buffer);
		return status;
	}
	drm_haiku_map map = {};
	map.offset = offset.offset;
	map.size = buffer.size;
	map.flags = DRM_HAIKU_MAP_WRITE | DRM_HAIKU_MAP_CLONEABLE;
	status = Ioctl(fd, DRM_HAIKU_IOCTL_MAP, &map);
	if (status != B_OK) {
		DestroyBuffer(fd, buffer);
		return status;
	}
	buffer.address = (void*)(addr_t)map.address;
	buffer.area = map.area;
	return B_OK;
}


inline bool
Clip(const fill_rect_params& rect, uint32 width, uint32 height,
	uint32& left, uint32& top, uint32& right, uint32& bottom)
{
	left = rect.left;
	top = rect.top;
	right = min_c((uint32)rect.right + 1, width);
	bottom = min_c((uint32)rect.bottom + 1, height);
	return left < right && top < bottom;
}


inline status_t
Wait(int fd, const GemBuffer& batchBuffer, int64 timeout = kCopyTimeout)
{
	drm_i915_gem_wait wait = {};
	wait.bo_handle = batchBuffer.handle;
	wait.timeout_ns = timeout;
	return Ioctl(fd, DRM_IOCTL_I915_GEM_WAIT, &wait);
}


inline status_t
Copy(int fd, const GemBuffer& batchBuffer, uint32 sourceHandle, uint32 sourcePitch,
	uint32 targetHandle, uint32 targetPitch, uint32 width, uint32 height,
	const fill_rect_params* list, uint32 count, bool& pending,
	int64 timeout = kCopyTimeout)
{
	uint32 left, top, right, bottom;
	status_t status = B_OK;
	while (count > 0 && status == B_OK) {
		uint32* batch = (uint32*)batchBuffer.address;
		drm_i915_gem_relocation_entry relocations[kCopiesPerBatch * 2];
		uint32 dwords = 0;
		uint32 copies = 0;
		for (; count > 0 && copies < kCopiesPerBatch; list++, count--) {
			if (!Clip(*list, width, height, left, top, right, bottom))
				continue;
			batch[dwords++] = kXySrcCopyBlt;
			batch[dwords++] = kRopCopy | kDepth32 | targetPitch;
			batch[dwords++] = top << 16 | left;
			batch[dwords++] = bottom << 16 | right;
			// destination address, relocated: buffer 1 (the frame buffer)
			drm_i915_gem_relocation_entry& to = relocations[copies * 2];
			memset(&to, 0, sizeof(to));
			to.target_handle = 1;
			to.offset = dwords * 4;
			to.read_domains = I915_GEM_DOMAIN_RENDER;
			to.write_domain = I915_GEM_DOMAIN_RENDER;
			batch[dwords++] = 0;
			batch[dwords++] = 0;
			batch[dwords++] = top << 16 | left;
			batch[dwords++] = sourcePitch;
			// source address, relocated: buffer 0 (the source)
			drm_i915_gem_relocation_entry& from = relocations[copies * 2 + 1];
			memset(&from, 0, sizeof(from));
			from.target_handle = 0;
			from.offset = dwords * 4;
			from.read_domains = I915_GEM_DOMAIN_RENDER;
			batch[dwords++] = 0;
			batch[dwords++] = 0;
			copies++;
		}
		if (copies == 0)
			break;
		batch[dwords++] = kMiBatchBufferEnd;
		if (dwords % 2 != 0)
			batch[dwords++] = 0;

		drm_i915_gem_exec_object2 objects[3] = {};
		objects[0].handle = sourceHandle;
		objects[1].handle = targetHandle;
		objects[1].flags = EXEC_OBJECT_WRITE;
		objects[2].handle = batchBuffer.handle;
		objects[2].relocation_count = copies * 2;
		objects[2].relocs_ptr = (uint64)(addr_t)relocations;

		drm_i915_gem_execbuffer2 execbuffer = {};
		execbuffer.buffers_ptr = (uint64)(addr_t)objects;
		execbuffer.buffer_count = 3;
		execbuffer.batch_len = dwords * 4;
		execbuffer.flags = I915_EXEC_BLT | I915_EXEC_HANDLE_LUT;
		status = Ioctl(fd, DRM_IOCTL_I915_GEM_EXECBUFFER2, &execbuffer);
		if (status != B_OK)
			return status;
		// Do not reuse the batch or its source until the blitter has retired.
		pending = true;
		status = Wait(fd, batchBuffer, timeout);
		if (status == B_OK)
			pending = false;
	}
	return status;
}

} // namespace I915

#endif
