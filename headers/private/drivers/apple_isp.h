/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _APPLE_ISP_H
#define _APPLE_ISP_H


/*!	The built-in camera of Apple Silicon Macs (the image signal processor,
	"apple,t8103-isp"), as the driver apple_isp publishes it:
	/dev/video/apple_isp/0.

	Frames are NV12: a plane of luma, \c stride bytes a row, then one of
	interleaved Cb and Cr at half the height and half the width, the same
	stride. Rec. 709, limited range. One opener streams at a time.

		int fd = open(APPLE_ISP_DEVICE, O_RDWR);
		apple_isp_info info;			ioctl(fd, APPLE_ISP_GET_INFO, ...)
		apple_isp_start start = { preset };	ioctl(fd, APPLE_ISP_START, ...)
		apple_isp_frame frame = { buffer, size, timeout };
		ioctl(fd, APPLE_ISP_READ_FRAME, &frame, sizeof(frame));	// repeatedly
		ioctl(fd, APPLE_ISP_STOP, NULL, 0);	// or close()

	The coprocessor is powered and its firmware runs only from START to STOP
	(GET_INFO starts it once, for a moment, to find the sensor).
*/


#include <Drivers.h>


#define APPLE_ISP_DEVICE		"/dev/video/apple_isp/0"
#define APPLE_ISP_MAX_PRESETS	16


enum {
	APPLE_ISP_GET_INFO = B_DEVICE_OP_CODES_END + 0x4950,
	APPLE_ISP_START,
	APPLE_ISP_STOP,
	APPLE_ISP_READ_FRAME,
	APPLE_ISP_GET_STATS
};


typedef struct apple_isp_preset {
	uint16		width;
	uint16		height;
		// of the frames
	uint16		crop_left;
	uint16		crop_top;
	uint16		crop_width;
	uint16		crop_height;
		// of the sensor's picture, which is scaled to width x height
} apple_isp_preset;


typedef struct apple_isp_info {
	uint32		sensor;
		// the sensor's model as the firmware reports it (0x364: IMX364)
	char		module[24];
		// the camera module's serial number
	uint32		firmware;
		// the firmware version the driver is for: 0x0d0500 (13.5.0)
	uint32		frame_rate;
		// frames per second, times 256
	uint32		preset_count;
	apple_isp_preset presets[APPLE_ISP_MAX_PRESETS];
		// the first is the largest
	bool		calibrated;
		// whether the sensor's calibration file (from the Mac's own
		// firmware, apple_firmware_import) is there
} apple_isp_info;


typedef struct apple_isp_start {
	uint32		preset;			// in: index into apple_isp_info::presets
	uint32		width;			// out
	uint32		height;			// out
	uint32		stride;			// out: bytes a row, both planes
	uint32		frame_size;		// out: bytes of a frame, both planes
} apple_isp_start;


typedef struct apple_isp_frame {
	void*		buffer;			// in: at least frame_size bytes
	uint32		buffer_size;	// in
	bigtime_t	timeout;		// in: relative, microseconds
	uint32		sequence;		// out: counts every frame the firmware made
	uint32		dropped;		// out: frames not read since the last one
	bigtime_t	timestamp;		// out: system_time() when it was done
} apple_isp_frame;


typedef struct apple_isp_stats {
	uint32		frames;			// made by the firmware since START
	uint32		read;			// handed out by READ_FRAME
	uint32		dropped;		// made and replaced before anyone read them
	uint32		errors;			// returned without a picture
	uint32		interrupts;
	uint32		firmware_memory;	// KiB the firmware asked for
	bigtime_t	started;		// system_time() of START
	bigtime_t	first_frame;	// of the first frame
} apple_isp_stats;


#endif	// _APPLE_ISP_H
