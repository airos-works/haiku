/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

#ifndef COMPOSITOR_TEST_NVIDIA_DISPLAY_H
#define COMPOSITOR_TEST_NVIDIA_DISPLAY_H

#include <fcntl.h>
#include <memory>
#include <sys/ioctl.h>
#include <unistd.h>

#include <GraphicsDefs.h>
#include <NvRmApi.h>
#include <NvRmDevice.h>

extern "C" {
#include "nv-haiku.h"
}


// The accelerant publishes an RM object instead of a DRM handle. Keep a
// duplicate alive for the whole test, including across a display change.
// The mapping and object must be released before the device and client.
class DisplayBuffer {
	struct Buffer {
		NvRmApi api;
		NvRmDevice device;
		NvRmObject object;
		NvRmMemoryMapping mapping;

		explicit Buffer(const nv_haiku_scanout_info& info)
			:
			device(api, 0),
			object(api, api.DupObject(device.Device().Get(), info.client, info.memory)),
			mapping(device.MapMemory(object.Get(), false, 0, info.size, 0))
		{
		}
	};

public:
	bool Open(bool piOnly = false)
	{
		if (piOnly || !_Get(fInfo) || !fInfo.width || !fInfo.height
			|| fInfo.bytes_per_row % 4 || fInfo.width > fInfo.bytes_per_row / 4
			|| uint64(fInfo.height) * fInfo.bytes_per_row > fInfo.size
			|| (fInfo.color_space != B_RGB32 && fInfo.color_space != B_RGBA32))
			return false;

		try {
			fBuffer.reset(new Buffer(fInfo));
		} catch (...) {
			return false;
		}
		return Mapped() && Unchanged();
	}

	bool Mapped() const { return fBuffer && fBuffer->mapping.Address(); }
	uint32 Width() const { return fInfo.width; }
	uint32 Height() const { return fInfo.height; }

	uint32 Pixel(uint32 x, uint32 y) const
	{
		const uint8* bits = (const uint8*)fBuffer->mapping.Address();
		const volatile uint32* row = (const volatile uint32*)(bits
			+ uint64(y) * fInfo.bytes_per_row);
		return row[x] & 0xffffff;
	}

	bool Unchanged() const
	{
		nv_haiku_scanout_info info = {};
		return _Get(info) && info.client == fInfo.client && info.memory == fInfo.memory
			&& info.width == fInfo.width && info.height == fInfo.height
			&& info.bytes_per_row == fInfo.bytes_per_row && info.size == fInfo.size
			&& info.color_space == fInfo.color_space;
	}

private:
	static bool _Get(nv_haiku_scanout_info& info)
	{
		int fd = open("/dev/" NVIDIA_CONTROL_DEVICE_NAME, O_RDWR | O_CLOEXEC);
		if (fd < 0)
			return false;
		bool ok = ioctl(fd, uint32(NV_HAIKU_BASE) + NV_HAIKU_GET_SCANOUT, &info, sizeof(info)) == 0;
		close(fd);
		return ok;
	}

	nv_haiku_scanout_info fInfo = {};
	std::unique_ptr<Buffer> fBuffer;
};

#endif
