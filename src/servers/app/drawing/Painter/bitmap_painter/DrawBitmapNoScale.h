/*
 * Copyright 2009, Christian Packmann.
 * Copyright 2008, Andrej Spielmann <andrej.spielmann@seh.ox.ac.uk>.
 * Copyright 2005-2014, Stephan Aßmus <superstippi@gmx.de>.
 * Copyright 2015, Julian Harnath <julian.harnath@rwth-aachen.de>
 * All rights reserved. Distributed under the terms of the MIT License.
 */
#ifndef DRAW_BITMAP_NO_SCALE_H
#define DRAW_BITMAP_NO_SCALE_H

#include <ByteOrder.h>

#include "BlendRows.h"
#include "IntPoint.h"
#include "IntRect.h"
#include "Painter.h"
#include "SystemPalette.h"


template<class BlendType>
struct DrawBitmapNoScale {
public:
	void
	Draw(PainterAggInterface& aggInterface, agg::rendering_buffer& bitmap,
		uint32 bytesPerSourcePixel, IntPoint offset, BRect destinationRect)
	{
		// NOTE: this would crash if destinationRect was large enough to read
		// outside the bitmap, so make sure this is not the case before calling
		// this function!
		uint8* dst = aggInterface.fBuffer.row_ptr(0);
		const uint32 dstBPR = aggInterface.fBuffer.stride();

		const uint8* src = bitmap.row_ptr(0);
		const uint32 srcBPR = bitmap.stride();

		const int32 left = (int32)destinationRect.left;
		const int32 top = (int32)destinationRect.top;
		const int32 right = (int32)destinationRect.right;
		const int32 bottom = (int32)destinationRect.bottom;

#if DEBUG_DRAW_BITMAP
	if (left - offset.x < 0
		|| left  - offset.x >= (int32)bitmap.width()
		|| right - offset.x >= (int32)srcBuffer.width()
		|| top - offset.y < 0
		|| top - offset.y >= (int32)bitmap.height()
		|| bottom - offset.y >= (int32)bitmap.height()) {
		char message[256];
		sprintf(message, "reading outside of bitmap (%ld, %ld, %ld, %ld) "
				"(%d, %d) (%ld, %ld)",
			left - offset.x, top - offset.y,
			right - offset.x, bottom - offset.y,
			bitmap.width(), bitmap.height(), offset.x, offset.y);
		debugger(message);
	}
#endif

		fColorMap = SystemPalette();
		fAlphaMask = aggInterface.fClippedAlphaMask;
		renderer_base& baseRenderer = aggInterface.fBaseRenderer;

		// copy rects, iterate over clipping boxes
		baseRenderer.first_clip_box();
		do {
			fRect.left  = max_c(baseRenderer.xmin(), left);
			fRect.right = min_c(baseRenderer.xmax(), right);
			if (fRect.left <= fRect.right) {
				fRect.top    = max_c(baseRenderer.ymin(), top);
				fRect.bottom = min_c(baseRenderer.ymax(), bottom);
				if (fRect.top <= fRect.bottom) {
					uint8* dstHandle = dst + fRect.top * dstBPR
						+ fRect.left * 4;
					const uint8* srcHandle = src
						+ (fRect.top  - offset.y) * srcBPR
						+ (fRect.left - offset.x) * bytesPerSourcePixel;

					for (; fRect.top <= fRect.bottom; fRect.top++) {
						static_cast<BlendType*>(this)->BlendRow(dstHandle,
							srcHandle, fRect.right - fRect.left + 1);

						dstHandle += dstBPR;
						srcHandle += srcBPR;
					}
				}
			}
		} while (baseRenderer.next_clip_box());
	}

protected:
	IntRect fRect;
	const rgb_color* fColorMap;
	const agg::clipped_alpha_mask* fAlphaMask;
};


struct CMap8Copy : public DrawBitmapNoScale<CMap8Copy>
{
	void BlendRow(uint8* dst, const uint8* src, int32 numPixels)
	{
		uint32* d = (uint32*)dst;
		const uint8* s = src;
		while (numPixels--) {
			const rgb_color c = fColorMap[*s++];
			*d++ = (c.alpha << 24) | (c.red << 16) | (c.green << 8) | (c.blue);
		}
	}
};


struct CMap8Over : public DrawBitmapNoScale<CMap8Over>
{
	void BlendRow(uint8* dst, const uint8* src, int32 numPixels)
	{
		uint32* d = (uint32*)dst;
		const uint8* s = src;
		while (numPixels--) {
			const rgb_color c = fColorMap[*s++];
			if (c.alpha)
				*d = (c.alpha << 24) | (c.red << 16)
					| (c.green << 8) | (c.blue);
			d++;
		}
	}
};


struct Bgr32Copy : public DrawBitmapNoScale<Bgr32Copy>
{
	void BlendRow(uint8* dst, const uint8* src, int32 numPixels)
	{
		memcpy(dst, src, numPixels * 4);
	}

	// A one-to-one tiled background can wrap in either direction. Keep
	// its phase relative to the original destination across clip boxes.
	static void DrawTiled(PainterAggInterface& target, agg::rendering_buffer& bitmap,
		IntPoint offset, IntRect destination, bool solid)
	{
		const int32 width = bitmap.width(), height = bitmap.height();
		// Match blend_color_hspan_copy_solid, which makes the output
		// opaque. A patterned copy keeps the source alpha.
		const uint32 alpha = solid ? B_HOST_TO_LENDIAN_INT32(0xff000000) : 0;
		renderer_base& renderer = target.fBaseRenderer;
		renderer.first_clip_box();
		do {
			int32 left = max_c(renderer.xmin(), destination.left);
			int32 right = min_c(renderer.xmax(), destination.right);
			int32 top = max_c(renderer.ymin(), destination.top);
			int32 bottom = min_c(renderer.ymax(), destination.bottom);
			if (left > right || top > bottom)
				continue;
			int32 start = (int64(left) - offset.x) % width;
			int32 row = (int64(top) - offset.y) % height;
			if (start < 0)
				start += width;
			if (row < 0)
				row += height;
			for (int32 y = top; y <= bottom; y++) {
				const uint8* src = bitmap.row_ptr(row);
				uint8* dst = target.fBuffer.row_ptr(y) + left * 4;
				int32 column = start;
				int32 remaining = right - left + 1;
				while (remaining > 0) {
					int32 count = min_c(width - column, remaining);
					for (int32 i = 0; i < count; i++) {
						uint32 pixel;
						memcpy(&pixel, src + (column + i) * 4, 4);
						pixel |= alpha;
						memcpy(dst + i * 4, &pixel, 4);
					}
					dst += count * 4;
					remaining -= count;
					column = 0;
				}
				if (++row == height)
					row = 0;
			}
		} while (renderer.next_clip_box());
	}
};


struct Bgr32Over : public DrawBitmapNoScale<Bgr32Over>
{
	void BlendRow(uint8* dst, const uint8* src, int32 numPixels)
	{
		uint32* d = (uint32*)dst;
		uint32* s = (uint32*)src;
		while (numPixels--) {
			if (*s != B_TRANSPARENT_MAGIC_RGBA32)
				*(uint32*)d = *(uint32*)s;
			d++;
			s++;
		}
	}
};


struct Bgr32Alpha : public DrawBitmapNoScale<Bgr32Alpha>
{
	void BlendRow(uint8* dst, const uint8* src, int32 numPixels)
	{
		BlendRows::BlendBitmap(dst, src, numPixels);
	}
};


struct Bgr32CopyMasked : public DrawBitmapNoScale<Bgr32CopyMasked>
{
	void BlendRow(uint8* dst, const uint8* src, int32 numPixels)
	{
		uint8 covers[numPixels];
		fAlphaMask->get_hspan(fRect.left, fRect.top, covers, numPixels);

		uint32* destination = (uint32*)dst;
		uint32* source = (uint32*)src;
		uint8* mask = (uint8*)&covers[0];

		while (numPixels--) {
			if (*mask != 0)
				*destination = *source;
			destination++;
			source++;
			mask++;
		}
	}
};


#endif // DRAW_BITMAP_NO_SCALE_H
