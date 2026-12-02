/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "AppleISPCamDevice.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <new>
#include <vector>

#include <Buffer.h>

#include "CamDebug.h"


static const bigtime_t kFrameTimeout = 1000000;


static inline uint8
clamp8(int32 value)
{
	return value < 0 ? 0 : value > 255 ? 255 : (uint8)value;
}


/*!	Rec. 709, limited range (what the ISP gives), to B_RGB32. */
static inline void
store_pixel(uint8* destination, int32 y, int32 cb, int32 cr)
{
	const int32 c = 298 * (y - 16) + 128;
	const int32 d = cb - 128;
	const int32 e = cr - 128;
	destination[0] = clamp8((c + 541 * d) >> 8);
	destination[1] = clamp8((c - 55 * d - 136 * e) >> 8);
	destination[2] = clamp8((c + 459 * e) >> 8);
	destination[3] = 255;
}


//	#pragma mark - the add-on's part


class AppleISPCamDeviceAddon : public CamDeviceAddon {
public:
	AppleISPCamDeviceAddon(WebCamMediaAddOn* webcam)
		:
		CamDeviceAddon(webcam)
	{
	}

	virtual const char* BrandName()
	{
		return "Apple";
	}

	virtual status_t Sniff(BUSBDevice* device)
	{
		// no USB device is this camera
		return ENODEV;
	}

	virtual CamDevice* Instantiate(CamRoster& roster, BUSBDevice* from)
	{
		return NULL;
	}

	virtual CamDevice* InstantiatePlatform(CamRoster& roster)
	{
		int fd = open(APPLE_ISP_DEVICE, O_RDWR | O_CLOEXEC);
		if (fd < 0)
			return NULL;
		apple_isp_info info;
		if (ioctl(fd, APPLE_ISP_GET_INFO, &info, sizeof(info)) != 0
			|| info.preset_count == 0) {
			close(fd);
			return NULL;
		}
		return new(std::nothrow) AppleISPCamDevice(*this, fd, info);
	}
};


extern "C" status_t
B_WEBCAM_MKINTFUNC(apple_isp)
(WebCamMediaAddOn* webcam, CamDeviceAddon** addon)
{
	*addon = new AppleISPCamDeviceAddon(webcam);
	return B_OK;
}


//	#pragma mark - the camera


AppleISPCamDevice::AppleISPCamDevice(CamDeviceAddon& addon, int fd,
	const apple_isp_info& info)
	:
	CamDevice(addon, NULL),
	fFD(fd),
	fInfo(info),
	fOutputWidth(320),
	fOutputHeight(240),
	fFrame(NULL)
{
	memset(&fStart, 0, sizeof(fStart));
	fModel.SetToFormat("Built-in camera (sensor %" B_PRIx32 ")", info.sensor);
	fFlavorInfoNameStr = "Built-in camera";
	fFlavorInfoInfoStr.SetToFormat("The camera of this Mac (sensor %"
		B_PRIx32 ", %ux%u at %.0f frames a second)", info.sensor,
		info.presets[0].width, info.presets[0].height,
		info.frame_rate / 256.0);
	fFlavorInfo.name = fFlavorInfoNameStr.String();
	fFlavorInfo.info = fFlavorInfoInfoStr.String();
	SetVideoFrame(BRect(0, 0, fOutputWidth - 1, fOutputHeight - 1));
	fInitStatus = B_OK;
}


AppleISPCamDevice::~AppleISPCamDevice()
{
	if (fTransferEnabled)
		StopTransfer();
	close(fFD);
	free(fFrame);
}


bool
AppleISPCamDevice::Matches(BUSBDevice* device)
{
	return false;
}


void
AppleISPCamDevice::Unplugged()
{
}


bool
AppleISPCamDevice::IsPlugged()
{
	return fFD >= 0;
}


const char*
AppleISPCamDevice::BrandName()
{
	return "Apple";
}


const char*
AppleISPCamDevice::ModelName()
{
	return fModel.String();
}


/*!	The smallest of the camera's sizes that holds width x height, of the
	sizes with the closest aspect; the largest if none does.
*/
uint32
AppleISPCamDevice::_PresetFor(uint32 width, uint32 height) const
{
	uint32 best = 0;
	uint64 bestScore = ~(uint64)0;
	for (uint32 i = 0; i < fInfo.preset_count; i++) {
		const apple_isp_preset& preset = fInfo.presets[i];
		bool large = preset.width >= width && preset.height >= height;
		// how much is lost to cropping, in thousandths, then the size
		uint64 a = (uint64)preset.width * height;
		uint64 b = (uint64)preset.height * width;
		uint64 crop = (a > b ? a - b : b - a) * 1000 / (a > b ? a : b);
		uint64 score = (large ? 0 : (1ULL << 62)) + (crop << 32)
			+ (uint64)preset.width * preset.height;
		if (score < bestScore) {
			bestScore = score;
			best = i;
		}
	}
	return best;
}


status_t
AppleISPCamDevice::StartTransfer()
{
	if (fTransferEnabled)
		return EALREADY;
	memset(&fStart, 0, sizeof(fStart));
	fStart.preset = _PresetFor(fOutputWidth, fOutputHeight);
	if (ioctl(fFD, APPLE_ISP_START, &fStart, sizeof(fStart)) != 0)
		return errno;
	free(fFrame);
	fFrame = (uint8*)malloc(fStart.frame_size);
	if (fFrame == NULL) {
		ioctl(fFD, APPLE_ISP_STOP, NULL, 0);
		return B_NO_MEMORY;
	}
	fTransferEnabled = true;
	return B_OK;
}


status_t
AppleISPCamDevice::StopTransfer()
{
	if (!fTransferEnabled)
		return EALREADY;
	fTransferEnabled = false;
	ioctl(fFD, APPLE_ISP_STOP, NULL, 0);
	return B_OK;
}


status_t
AppleISPCamDevice::SuggestVideoFrame(uint32& width, uint32& height)
{
	// what applications have come to expect of a camera
	width = 320;
	height = 240;
	return AcceptVideoFrame(width, height);
}


status_t
AppleISPCamDevice::AcceptVideoFrame(uint32& width, uint32& height)
{
	if (width == 0 || height == 0) {
		width = 320;
		height = 240;
	}
	if (width > 4096 || height > 4096)
		return B_BAD_VALUE;
	fOutputWidth = width;
	fOutputHeight = height;
	SetVideoFrame(BRect(0, 0, width - 1, height - 1));
	return B_OK;
}


float
AppleISPCamDevice::FrameRate()
{
	return fInfo.frame_rate / 256.0f;
}


status_t
AppleISPCamDevice::FillFrameBuffer(BBuffer* buffer, bigtime_t* stamp)
{
	if (!fTransferEnabled || fFrame == NULL)
		return B_NO_INIT;
	const uint32 width = fOutputWidth;
	const uint32 height = fOutputHeight;
	if (buffer->SizeAvailable() < (size_t)width * height * 4)
		return B_BUFFER_OVERFLOW;

	apple_isp_frame frame = {};
	frame.buffer = fFrame;
	frame.buffer_size = fStart.frame_size;
	frame.timeout = kFrameTimeout;
	if (ioctl(fFD, APPLE_ISP_READ_FRAME, &frame, sizeof(frame)) != 0)
		return errno;
	if (stamp != NULL)
		*stamp = frame.timestamp;

	_Convert((uint8*)buffer->Data(), width * 4, width, height);
	return B_OK;
}


void
AppleISPCamDevice::_Convert(uint8* destination, uint32 bytesPerRow,
	uint32 width, uint32 height) const
{
	const uint32 sourceWidth = fStart.width;
	const uint32 sourceHeight = fStart.height;
	const uint32 stride = fStart.stride;

	// the middle of the picture at the destination's aspect
	uint32 cropWidth, cropHeight;
	if ((uint64)sourceWidth * height > (uint64)sourceHeight * width) {
		cropHeight = sourceHeight;
		cropWidth = max_c((uint64)sourceHeight * width / height, 1);
	} else {
		cropWidth = sourceWidth;
		cropHeight = max_c((uint64)sourceWidth * height / width, 1);
	}
	const uint32 left = ((sourceWidth - cropWidth) / 2) & ~1u;
	const uint32 top = ((sourceHeight - cropHeight) / 2) & ~1u;

	std::vector<uint32> columns(width);
	for (uint32 x = 0; x < width; x++)
		columns[x] = left + (uint64)x * cropWidth / width;

	const uint8* chroma = fFrame + (size_t)stride * sourceHeight;
	for (uint32 y = 0; y < height; y++) {
		const uint32 sourceY = top + (uint64)y * cropHeight / height;
		const uint8* line = fFrame + (size_t)sourceY * stride;
		const uint8* chromaLine = chroma + (size_t)(sourceY / 2) * stride;
		uint8* out = destination + (size_t)y * bytesPerRow;
		for (uint32 x = 0; x < width; x++, out += 4) {
			const uint32 column = columns[x];
			const uint8* pair = chromaLine + (column & ~1u);
			store_pixel(out, line[column], pair[0], pair[1]);
		}
	}
}
