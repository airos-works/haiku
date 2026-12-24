/*
 * Copyright 2002-2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef IMAGE_ORIENTATION_H
#define IMAGE_ORIENTATION_H


#include <SupportDefs.h>


/*!	Where the pixels of a picture go that is stored lying on its side, or
	mirrored. The orientation is the one of EXIF: 1 is upright, and from 5 on,
	the stored rows are columns of the bitmap.
*/
struct OrientedLayout {
	// the bitmap
	int32	width;
	int32	height;

	// in bytes: where the first stored pixel goes, the way from there to the
	// next one in its row, and to the one below it
	ssize_t	offset;
	ssize_t	xStep;
	ssize_t	yStep;

	OrientedLayout(int32 storedWidth, int32 storedHeight, int32 orientation,
			int32 bytesPerPixel, int32 rowBytes = 0)
	{
		const bool turned = orientation > 4;
		width = turned ? storedHeight : storedWidth;
		height = turned ? storedWidth : storedHeight;
		if (rowBytes == 0)
			rowBytes = width * bytesPerPixel;

		const bool xFlipped = orientation == 2 || orientation == 3
			|| orientation == 6 || orientation == 7;
		const bool yFlipped = orientation == 3 || orientation == 4
			|| orientation == 7 || orientation == 8;
		const ssize_t right = xFlipped ? -bytesPerPixel : bytesPerPixel;
		const ssize_t down = yFlipped ? -rowBytes : rowBytes;

		offset = 0;
		if (xFlipped)
			offset += (ssize_t)(width - 1) * bytesPerPixel;
		if (yFlipped)
			offset += (ssize_t)(height - 1) * rowBytes;
		xStep = turned ? down : right;
		yStep = turned ? right : down;
	}
};


/*!	Copies rows of finished pixels to their places in a rotated or mirrored
	image. A row may become a column there: small blocks at a time keep the
	number of cache lines in use low.
*/
template<typename Pixel> static void
place_rows(const uint8* in, int32 inRowBytes, int32 width, int32 rowCount,
	uint8* out, ssize_t xStep, ssize_t yStep)
{
	const int32 kBlockSize = 16;
	for (int32 startY = 0; startY < rowCount; startY += kBlockSize) {
		const int32 endY = min_c(startY + kBlockSize, rowCount);
		for (int32 blockX = 0; blockX < width; blockX += kBlockSize) {
			const int32 endX = min_c(blockX + kBlockSize, width);
			for (int32 y = startY; y < endY; y++) {
				const Pixel* from
					= (const Pixel*)(in + (ssize_t)y * inRowBytes);
				uint8* to = out + y * yStep + blockX * xStep;
				for (int32 x = blockX; x < endX; x++) {
					*(Pixel*)to = from[x];
					to += xStep;
				}
			}
		}
	}
}


#endif	// IMAGE_ORIENTATION_H
