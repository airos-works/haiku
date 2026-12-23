/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef COMPOSITOR_TEST_PI_DISPLAY_H
#define COMPOSITOR_TEST_PI_DISPLAY_H

#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <rpi_display.h>


// Sample the published B_RGB32 buffer without flushing or rescaling a
// whole desktop. A mode change invalidates the measurement.
class PiDisplay {
public:
	~PiDisplay()
	{
		if (fMap.address)
			delete_area(fMap.area);
		if (fFD >= 0)
			close(fFD);
	}

	bool Open()
	{
		fFD = open("/dev/" RPI_DISPLAY_DEVICE, O_RDONLY | O_CLOEXEC);
		return fFD >= 0 && ioctl(fFD, RPI_DISPLAY_GET_STATE, &fInfo, sizeof(fInfo)) == 0
			&& fInfo.version == RPI_DISPLAY_VERSION && fInfo.width && fInfo.height
			&& fInfo.bytes_per_row % 4 == 0 && fInfo.width <= fInfo.bytes_per_row / 4
			&& ioctl(fFD, RPI_DISPLAY_CLONE_FRAME_BUFFER, &fMap, sizeof(fMap)) == 0
			&& fMap.address && uint64(fInfo.height) * fInfo.bytes_per_row <= fMap.size
			&& Unchanged();
	}

	bool Unchanged() const
	{
		rpi_display_shared_info current;
		return ioctl(fFD, RPI_DISPLAY_GET_STATE, &current, sizeof(current)) == 0
			&& current.generation == fInfo.generation;
	}

	bool Mapped() const { return fMap.address != NULL; }
	uint32 Width() const { return fInfo.width; }
	uint32 Height() const { return fInfo.height; }

	uint32 Pixel(uint32 x, uint32 y) const
	{
		const volatile uint32* row = (const volatile uint32*)
			((const uint8*)fMap.address + size_t(y) * fInfo.bytes_per_row);
		return row[x] & 0xffffff;
	}

private:
	int fFD = -1;
	area_info fMap = {};
	rpi_display_shared_info fInfo = {};
};

#endif
