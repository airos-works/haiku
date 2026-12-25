/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

#ifndef COMPOSITOR_TEST_DISPLAY_BUFFER_H
#define COMPOSITOR_TEST_DISPLAY_BUFFER_H

#ifdef COMPOSITOR_TEST_NVIDIA
#include "NvidiaDisplay.h"
#else

#include <fcntl.h>
#include <stdio.h>

#include "DisplayAccelerant.h"
#include "I915Blitter.h"
#include "PiDisplay.h"
#include "amdgpu_drm.h"


// Sample the published display in device pixels without asking app_server
// to flush. Reject measurements spanning a change of the scanout buffer.
class DisplayBuffer {
public:
	~DisplayBuffer()
	{
		if (fMap.address) {
			drm_haiku_unmap unmap = {};
			unmap.address = fMap.address;
			I915::Ioctl(fFD, DRM_HAIKU_IOCTL_UNMAP, &unmap);
		}
		if (fRockMap.address)
			delete_area(fRockMap.area);
		if (fFD >= 0)
			close(fFD);
	}

	bool Open(bool piOnly = false)
	{
		if (piOnly)
			return fPi.Open();
		fFD = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
		if (fFD < 0)
			return fPi.Open() || (!fPi.Mapped() && _OpenRock());
		drm_haiku_device_info info = {};
		fTarget.op = DRM_HAIKU_SCANOUT_GET;
		if (I915::Ioctl(fFD, DRM_HAIKU_IOCTL_DEVICE_INFO, &info) != B_OK
			|| I915::Ioctl(fFD, DRM_HAIKU_IOCTL_SCANOUT, &fTarget) != B_OK
			|| !fTarget.width || !fTarget.height || fTarget.pitch % 4
			|| fTarget.width > fTarget.pitch / 4
			|| (uint64)fTarget.height * fTarget.pitch > fTarget.size)
			return false;

		if (info.vendor_id == 0x8086) {
			drm_i915_gem_mmap_offset offset = {};
			offset.handle = fTarget.handle;
			offset.flags = I915_MMAP_OFFSET_WB;
			if (I915::Ioctl(fFD, DRM_IOCTL_I915_GEM_MMAP_OFFSET, &offset) != B_OK)
				return false;
			fMap.offset = offset.offset;
		} else if (info.vendor_id == 0x1002) {
			drm_amdgpu_gem_mmap offset = {};
			offset.in.handle = fTarget.handle;
			if (I915::Ioctl(fFD, DRM_IOCTL_AMDGPU_GEM_MMAP, &offset) != B_OK)
				return false;
			fMap.offset = offset.out.addr_ptr;
		} else
			return false;
		fMap.size = (fTarget.size + B_PAGE_SIZE - 1) & ~(uint64)(B_PAGE_SIZE - 1);
		return I915::Ioctl(fFD, DRM_HAIKU_IOCTL_MAP, &fMap) == B_OK
			&& fMap.address && Unchanged();
	}

	bool Mapped() const { return fPi.Mapped() || fMap.address || fRockMap.address; }
	uint32 Width() const { return fPi.Mapped() ? fPi.Width() : fTarget.width; }
	uint32 Height() const { return fPi.Mapped() ? fPi.Height() : fTarget.height; }

	uint32 Pixel(uint32 x, uint32 y) const
	{
		if (fPi.Mapped())
			return fPi.Pixel(x, y);
		addr_t bits = fRockMap.address ? (addr_t)fRockMap.address : (addr_t)fMap.address;
		const volatile uint32* row = (const volatile uint32*)(bits + (uint64)y * fTarget.pitch);
		return row[x] & 0xffffff;
	}

	bool Unchanged() const
	{
		if (fPi.Mapped())
			return fPi.Unchanged();
		if (fRockMap.address) {
			RK3588Display::AccelerantInfo now = {};
			return _RockInfo(now) && now.sharedArea == fRock.sharedArea
				&& now.frameBufferPhysical == fRock.frameBufferPhysical
				&& now.width == fRock.width && now.height == fRock.height
				&& now.bytesPerRow == fRock.bytesPerRow;
		}
		drm_haiku_scanout current = {};
		current.op = DRM_HAIKU_SCANOUT_GET;
		return I915::Ioctl(fFD, DRM_HAIKU_IOCTL_SCANOUT, &current) == B_OK
			&& current.generation == fTarget.generation;
	}

private:
	bool _RockInfo(RK3588Display::AccelerantInfo& info) const
	{
		info.version = RK3588Display::kAccelerantVersion;
		return ioctl(fFD, RK3588Display::kGetAccelerantInfo, &info, sizeof(info)) == 0
			&& info.version == RK3588Display::kAccelerantVersion
			&& (info.flags & RK3588Display::kAccelerantAcquired);
	}

	// Clone the active scanout. Never acquire it or change the display
	// configuration. In particular, a dual-output layout can change pitch.
	bool _OpenRock()
	{
		char path[B_PATH_NAME_LENGTH];
		snprintf(path, sizeof(path), "/dev/%s", RK3588Display::kDevicePath);
		fFD = open(path, O_RDONLY | O_CLOEXEC);
		if (fFD < 0 || !_RockInfo(fRock) || !fRock.width || !fRock.height
			|| fRock.bytesPerRow % 4 || fRock.width > fRock.bytesPerRow / 4)
			return false;
		fTarget.width = fRock.width;
		fTarget.height = fRock.height;
		fTarget.pitch = fRock.bytesPerRow;
		return ioctl(fFD, RK3588Display::kCloneFrameBuffer, &fRockMap, sizeof(fRockMap)) == 0
			&& fRockMap.address && uint64(fRock.height) * fRock.bytesPerRow <= fRockMap.size
			&& Unchanged();
	}

	PiDisplay fPi;
	RK3588Display::AccelerantInfo fRock = {};
	area_info fRockMap = {};
	int fFD = -1;
	drm_haiku_map fMap = {};
	drm_haiku_scanout fTarget = {};
};

#endif
#endif
