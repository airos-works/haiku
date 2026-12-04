/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

#include "frame_scale.h"

#include <stdlib.h>


/*	One channel: \a count samples a row, \a step bytes apart (the first at
	the row's start), \a wide: two bytes a sample. 16.16 fixed point; the
	positions of the target's samples' centres in the source's. */
static void
scale_channel(const uint8_t* source, uint32_t width, uint32_t height,
	size_t stride, uint8_t* target, uint32_t targetWidth,
	uint32_t targetHeight, size_t targetStride, uint32_t step, int wide)
{
	if (width == 0 || height == 0 || targetWidth == 0 || targetHeight == 0)
		return;

	// where each target column takes its two source samples, and how much
	// of the second
	uint32_t* columns = (uint32_t*)malloc(sizeof(uint32_t) * 2 * targetWidth);
	if (columns == NULL)
		return;
	int64_t dx = ((int64_t)width << 16) / targetWidth;
	for (uint32_t x = 0; x < targetWidth; x++) {
		int64_t position = (int64_t)x * dx + dx / 2 - 0x8000;
		if (position < 0)
			position = 0;
		uint32_t left = (uint32_t)(position >> 16);
		uint32_t fraction = (uint32_t)(position & 0xffff) >> 8;
		if (left >= width - 1) {
			left = width - 1;
			fraction = 0;
		}
		columns[x * 2] = left;
		columns[x * 2 + 1] = fraction;
	}

	int64_t dy = ((int64_t)height << 16) / targetHeight;
	for (uint32_t y = 0; y < targetHeight; y++) {
		int64_t position = (int64_t)y * dy + dy / 2 - 0x8000;
		if (position < 0)
			position = 0;
		uint32_t top = (uint32_t)(position >> 16);
		uint32_t fy = (uint32_t)(position & 0xffff) >> 8;
		if (top >= height - 1) {
			top = height - 1;
			fy = 0;
		}
		const uint8_t* row0 = source + (size_t)top * stride;
		const uint8_t* row1 = fy != 0 ? row0 + stride : row0;
		uint8_t* out = target + (size_t)y * targetStride;
		for (uint32_t x = 0; x < targetWidth; x++) {
			uint32_t left = columns[x * 2];
			uint32_t fx = columns[x * 2 + 1];
			size_t a = (size_t)left * step;
			size_t b = fx != 0 ? a + step : a;
			uint32_t s00, s01, s10, s11;
			if (wide) {
				s00 = row0[a] | (row0[a + 1] << 8);
				s01 = row0[b] | (row0[b + 1] << 8);
				s10 = row1[a] | (row1[a + 1] << 8);
				s11 = row1[b] | (row1[b + 1] << 8);
			} else {
				s00 = row0[a];
				s01 = row0[b];
				s10 = row1[a];
				s11 = row1[b];
			}
			// 8.8 weights: the sum is the sample * 65536
			uint32_t upper = s00 * (256 - fx) + s01 * fx;
			uint32_t bottom = s10 * (256 - fx) + s11 * fx;
			uint32_t value = (upper * (256 - fy) + bottom * fy + 0x8000) >> 16;
			size_t at = (size_t)x * step;
			if (wide) {
				out[at] = (uint8_t)value;
				out[at + 1] = (uint8_t)(value >> 8);
			} else
				out[at] = (uint8_t)value;
		}
	}
	free(columns);
}


size_t
frame_bytes(frame_layout layout, uint32_t width, uint32_t height,
	uint32_t stride)
{
	(void)width;
	switch (layout) {
		case FRAME_I420:
		case FRAME_NV12:
		case FRAME_P010:
			return (size_t)stride * (height + (height + 1) / 2);
		default:
			return (size_t)stride * height;
	}
}


void
frame_scale(frame_layout layout, const uint8_t* source, uint32_t width,
	uint32_t height, uint32_t stride, uint8_t* target, uint32_t targetWidth,
	uint32_t targetHeight, uint32_t targetStride)
{
	uint32_t chromaWidth = (width + 1) / 2;
	uint32_t chromaHeight = (height + 1) / 2;
	uint32_t targetChromaWidth = (targetWidth + 1) / 2;
	uint32_t targetChromaHeight = (targetHeight + 1) / 2;
	const uint8_t* sourceChroma = source + (size_t)stride * height;
	uint8_t* targetChroma = target + (size_t)targetStride * targetHeight;

	switch (layout) {
		case FRAME_I420:
		{
			scale_channel(source, width, height, stride, target, targetWidth,
				targetHeight, targetStride, 1, 0);
			// Cb, then Cr, half the stride
			for (int plane = 0; plane < 2; plane++) {
				scale_channel(sourceChroma
						+ (size_t)plane * (stride / 2) * chromaHeight,
					chromaWidth, chromaHeight, stride / 2,
					targetChroma
						+ (size_t)plane * (targetStride / 2) * targetChromaHeight,
					targetChromaWidth, targetChromaHeight, targetStride / 2, 1,
					0);
			}
			break;
		}

		case FRAME_NV12:
		case FRAME_P010:
		{
			int wide = layout == FRAME_P010;
			uint32_t bytes = wide ? 2 : 1;
			scale_channel(source, width, height, stride, target, targetWidth,
				targetHeight, targetStride, bytes, wide);
			for (uint32_t c = 0; c < 2; c++) {
				scale_channel(sourceChroma + c * bytes, chromaWidth,
					chromaHeight, stride, targetChroma + c * bytes,
					targetChromaWidth, targetChromaHeight, targetStride,
					2 * bytes, wide);
			}
			break;
		}

		case FRAME_YUYV:
			// luma every other byte, Cb at 1 and Cr at 3 of each pair
			scale_channel(source, width, height, stride, target, targetWidth,
				targetHeight, targetStride, 2, 0);
			scale_channel(source + 1, chromaWidth, height, stride, target + 1,
				targetChromaWidth, targetHeight, targetStride, 4, 0);
			scale_channel(source + 3, chromaWidth, height, stride, target + 3,
				targetChromaWidth, targetHeight, targetStride, 4, 0);
			break;

		case FRAME_RGB32:
			for (uint32_t c = 0; c < 4; c++) {
				scale_channel(source + c, width, height, stride, target + c,
					targetWidth, targetHeight, targetStride, 4, 0);
			}
			break;
	}
}
