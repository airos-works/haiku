/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "AvdDevice.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __HAIKU__
#	include <sys/ioctl.h>
#endif


AvdDevice::AvdDevice()
	:
	fDevice(-1),
	fFake(false),
	fNextFake(0x4000),
	fPipeTime(0),
	fPictures(0)
{
}


AvdDevice::~AvdDevice()
{
	Close();
}


status_t
AvdDevice::Open(bool fake)
{
	if (IsOpen())
		return B_OK;
	fPipeTime = 0;
	fPictures = 0;
#ifdef __HAIKU__
	if (!fake && getenv("AVD_FAKE") == NULL) {
		fDevice = open(APPLE_AVD_DEVICE_PATH, O_RDWR | O_CLOEXEC);
		return fDevice >= 0 ? B_OK : errno;
	}
#endif
	fFake = true;
	fNextFake = 0x4000;
	fRecorded.clear();
	return B_OK;
}


void
AvdDevice::Close()
{
	// the driver frees the buffers with the file descriptor
	if (fDevice >= 0)
		close(fDevice);
	fDevice = -1;
	fFake = false;
}


status_t
AvdDevice::Allocate(AvdBuffer& buffer, size_t size)
{
	size = (size + 16383) & ~(size_t)16383;
	if (fFake) {
		buffer.address = (uint8*)calloc(1, size);
		if (buffer.address == NULL)
			return B_NO_MEMORY;
		buffer.id = 0;
		buffer.area = -1;
		buffer.size = size;
		buffer.device = fNextFake;
		fNextFake += size + 16384;
		return B_OK;
	}
#ifdef __HAIKU__
	apple_avd_allocate request;
	memset(&request, 0, sizeof(request));
	request.size = size;
	if (ioctl(fDevice, APPLE_AVD_ALLOCATE, &request, sizeof(request)) != 0)
		return errno;
	buffer.id = request.buffer;
	buffer.area = request.area;
	buffer.address = (uint8*)request.address;
	buffer.size = request.size;
	buffer.device = request.device_address;
	return B_OK;
#else
	return B_NOT_SUPPORTED;
#endif
}


void
AvdDevice::Free(AvdBuffer& buffer)
{
	if (fFake) {
		free(buffer.address);
		buffer = AvdBuffer();
		return;
	}
#ifdef __HAIKU__
	if (buffer.area >= 0)
		delete_area(buffer.area);
	if (fDevice >= 0 && buffer.id != 0xffffffff)
		ioctl(fDevice, APPLE_AVD_FREE, &buffer.id, sizeof(buffer.id));
#endif
	buffer = AvdBuffer();
}


void
AvdDevice::SyncForDevice(const AvdBuffer& buffer, size_t offset, size_t size)
{
	if (fFake || !buffer.IsValid())
		return;
#ifdef __HAIKU__
	apple_avd_sync request = { buffer.id, APPLE_AVD_SYNC_FOR_DEVICE, offset,
		size };
	ioctl(fDevice, APPLE_AVD_SYNC, &request, sizeof(request));
#endif
}


void
AvdDevice::SyncForCpu(const AvdBuffer& buffer, size_t offset, size_t size)
{
	if (fFake || !buffer.IsValid())
		return;
#ifdef __HAIKU__
	apple_avd_sync request = { buffer.id, APPLE_AVD_SYNC_FOR_CPU, offset,
		size };
	ioctl(fDevice, APPLE_AVD_SYNC, &request, sizeof(request));
#endif
}


status_t
AvdDevice::Decode(uint32 pipe, const uint32* words, uint32 count,
	uint32& status, uint32 submits)
{
	fPictures++;
	if (fFake) {
		fRecorded.push_back(std::vector<uint32>(words, words + count));
		fRecordedSubmits.push_back(submits);
		status = 0x2c43108;
		return B_OK;
	}
#ifdef __HAIKU__
	apple_avd_decode request;
	memset(&request, 0, sizeof(request));
	request.pipe = pipe;
	request.count = count;
	request.words = words;
	request.submits = submits;
	status_t result = B_OK;
	if (ioctl(fDevice, APPLE_AVD_DECODE, &request, sizeof(request)) != 0)
		result = errno;
	status = request.status;
	fPipeTime += request.pipe_time;
	return result;
#else
	return B_NOT_SUPPORTED;
#endif
}
