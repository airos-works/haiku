/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef COMPOSITOR_SCALE_H
#define COMPOSITOR_SCALE_H

#include <math.h>
#include <Region.h>


// Use the same half-open grid as DrawingEngine::_ScaleRegion. Scene damage,
// buffer frames and blend operations are always in drawing-buffer pixels.
inline BRect
compositor_pixels(BRect frame, float scale)
{
	return BRect(floorf(frame.left * scale), floorf(frame.top * scale),
		floorf((frame.right + 1) * scale) - 1,
		floorf((frame.bottom + 1) * scale) - 1);
}


inline BRegion
compositor_pixels(const BRegion& region, float scale)
{
	if (scale == 1)
		return region;
	BRegion pixels;
	for (int32 i = 0; i < region.CountRects(); i++)
		pixels.Include(compositor_pixels(region.RectAt(i), scale));
	return pixels;
}

#endif
