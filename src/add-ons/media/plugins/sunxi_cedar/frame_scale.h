/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef FRAME_SCALE_H
#define FRAME_SCALE_H

/*	A decoded picture in one of the layouts the hardware decoders' Media Kit
	add-ons hand out (sunxi_cedar, apple_avd), scaled to another size: a
	stream whose pictures change their size in the middle (adaptive
	streaming) goes on at the size the caller negotiated (the Media Kit
	does not negotiate again) instead of ending there.

	The layouts, each with the chroma after the last luma row:
	- FRAME_I420: luma, then a Cb and a Cr plane of half the stride, (height
	  + 1) / 2 rows each;
	- FRAME_NV12: luma, then (height + 1) / 2 rows of Cb Cr pairs;
	- FRAME_P010: as NV12, two bytes (little endian) a sample;
	- FRAME_YUYV: B_YCbCr422, Y0 Cb Y1 Cr;
	- FRAME_RGB32: B_RGB32, four bytes a pixel.
	Each channel is scaled on its own, bilinear, with the samples' centres
	where they are in the picture (chroma at its own resolution). */

#include <stddef.h>
#include <stdint.h>


#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	FRAME_I420,
	FRAME_NV12,
	FRAME_P010,
	FRAME_YUYV,
	FRAME_RGB32
} frame_layout;

/*! The bytes a picture of this size and stride takes. */
size_t frame_bytes(frame_layout layout, uint32_t width, uint32_t height,
	uint32_t stride);

/*! \a source (\a width x \a height, \a stride bytes a luma row) into
	\a target at its size. */
void frame_scale(frame_layout layout, const uint8_t* source, uint32_t width,
	uint32_t height, uint32_t stride, uint8_t* target, uint32_t targetWidth,
	uint32_t targetHeight, uint32_t targetStride);

#ifdef __cplusplus
}
#endif

#endif	// FRAME_SCALE_H
