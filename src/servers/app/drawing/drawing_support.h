/*
 * Copyright 2005-2007, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Stephan Aßmus <superstippi@gmx.de>
 */
#ifndef DRAWING_SUPPORT_H
#define DRAWING_SUPPORT_H


#include <SupportDefs.h>
#include <string.h>

#include "BlendRows.h"

class BRect;


// gfxset32
// * numBytes is expected to be a multiple of 4
static inline void
gfxset32(uint8* dst, uint32 color, int32 numBytes)
{
#ifdef __x86_64__
	if (numBytes >= 1024) {
		// Takes a while to start, and then writes whole cache lines, without
		// reading them first
		size_t count = numBytes / 4;
		asm volatile("rep stosl" : "+D" (dst), "+c" (count) : "a" (color)
			: "memory");
		return;
	}
#endif
	uint64 s64 = ((uint64)color << 32) | color;
	if (numBytes >= 8 && ((addr_t)dst % 8 != 0)) {
		*(uint32*)dst = color;
		numBytes -= 4;
		dst += 4;
	}
	while (numBytes >= 8) {
		*(uint64*)dst = s64;
		numBytes -= 8;
		dst += 8;
	}
	if (numBytes == 4) {
		*(uint32*)dst = color;
	}
}

union pixel32 {
	uint32	data32;
	uint8	data8[4];
};

// blend_line32
static inline void
blend_line32(uint8* buffer, int32 pixels, uint8 r, uint8 g, uint8 b, uint8 a)
{
	// opaque afterwards, as with BLEND()
	const uint8 color[4] = { (uint8)((b * a) >> 8), (uint8)((g * a) >> 8),
		(uint8)((r * a) >> 8), 0 };
	BlendRows::BlendColor(buffer, color, 255 - a, pixels);
}

void align_rect_to_pixels(BRect* rect);

#endif	// DRAWING_SUPPORT_H
