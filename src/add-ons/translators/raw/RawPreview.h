/*
 * Copyright 2027, air/OS.
 * Distributed under the terms of the MIT License.
 */
#ifndef RAW_PREVIEW_H
#define RAW_PREVIEW_H

#include <SupportDefs.h>


// LibRaw's flip uses dcraw bit flags. A half-turn cannot be distinguished
// from a preview the camera has turned already by comparing dimensions.
static inline int32
preview_orientation(uint32 flip)
{
	switch (flip) {
		case 0: return 1;
		case 5: return 8;
		case 6: return 6;
		default: return 0;
	}
}


static inline bool
preview_matches(uint32 width, uint32 height, uint32 fullWidth, uint32 fullHeight)
{
	// The active sensor area often includes a few extra pixels at the edges.
	// Allow one percent, using the unscaled JPEG dimensions before rounding.
	uint64 a = (uint64)width * fullHeight;
	uint64 b = (uint64)height * fullWidth;
	return a != 0 && b != 0 && max_c(a, b) - min_c(a, b) <= max_c(a, b) / 100;
}


static inline bool
black_edge(const uint8* pixel, size_t step, uint32 count)
{
	// Tolerate occasional JPEG ringing at the edge of the frame.
	uint32 allowed = count / 100;
	for (uint32 i = 0; i < count; i++) {
		const uint8* p = pixel + i * step;
		if ((p[0] > 24 || p[1] > 24 || p[2] > 24) && allowed-- == 0)
			return false;
	}
	return true;
}


static inline bool
preview_has_border(const uint8* pixels, uint32 width, uint32 height)
{
	const size_t stride = width * 4;
	return black_edge(pixels, 4, width)
		|| black_edge(pixels + stride * (height - 1), 4, width)
		|| black_edge(pixels, stride, height)
		|| black_edge(pixels + stride - 4, stride, height);
}


#endif
