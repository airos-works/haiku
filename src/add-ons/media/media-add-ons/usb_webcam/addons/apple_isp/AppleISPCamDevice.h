/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _APPLE_ISP_CAM_DEVICE_H
#define _APPLE_ISP_CAM_DEVICE_H


#include "CamDevice.h"

#include <apple_isp.h>


/*!	The built-in camera of Apple Silicon Macs, through the driver apple_isp
	(/dev/video/apple_isp/0): not a USB device, so it is found once when the
	add-on starts (CamDeviceAddon::InstantiatePlatform()), and never
	unplugged. Frames are NV12 from the driver, converted to B_RGB32 at the
	size the consumer asked for (the nearest of the camera's sizes that is
	at least as large, cropped to the aspect and scaled).
*/
class AppleISPCamDevice : public CamDevice {
public:
								AppleISPCamDevice(CamDeviceAddon& addon,
									int fd, const apple_isp_info& info);
	virtual						~AppleISPCamDevice();

	virtual	bool				Matches(BUSBDevice* device);
	virtual	void				Unplugged();
	virtual	bool				IsPlugged();
	virtual	const char*			BrandName();
	virtual	const char*			ModelName();

	virtual	status_t			StartTransfer();
	virtual	status_t			StopTransfer();
	virtual	status_t			SuggestVideoFrame(uint32& width,
									uint32& height);
	virtual	status_t			AcceptVideoFrame(uint32& width,
									uint32& height);
	virtual	float				FrameRate();
	virtual	status_t			FillFrameBuffer(BBuffer* buffer,
									bigtime_t* stamp = NULL);

private:
			uint32				_PresetFor(uint32 width, uint32 height) const;
			void				_Convert(uint8* destination,
									uint32 bytesPerRow, uint32 width,
									uint32 height) const;

			int					fFD;
			apple_isp_info		fInfo;
			apple_isp_start		fStart;
			uint32				fOutputWidth;
			uint32				fOutputHeight;
			uint8*				fFrame;
			BString				fModel;
};


#endif	// _APPLE_ISP_CAM_DEVICE_H
