/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "Raster.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <new>

#include "Parallel.h"


// Nothing larger is expected to be an image, and not a damaged file.
static const uint64_t kMaxPixels = sizeof(size_t) > 4 ? (uint64_t)1 << 31
	: (uint64_t)1 << 28;


PixelRect
PixelRect::Intersect(const PixelRect& other) const
{
	PixelRect result(std::max(left, other.left), std::max(top, other.top),
		std::min(right, other.right), std::min(bottom, other.bottom));
	if (result.IsEmpty())
		return PixelRect();
	return result;
}


PixelRect
PixelRect::Unite(const PixelRect& other) const
{
	if (IsEmpty())
		return other;
	if (other.IsEmpty())
		return *this;
	return PixelRect(std::min(left, other.left), std::min(top, other.top),
		std::max(right, other.right), std::max(bottom, other.bottom));
}


// #pragma mark - Raster


Raster::Raster(int width, int height, bool hasAlpha)
	:
	fWidth(width),
	fHeight(height),
	fStride(width),
	fPixels(NULL),
	fHasAlpha(hasAlpha),
	fOwnsPixels(true)
{
	if (width > 0 && height > 0
		&& (uint64_t)width * height <= kMaxPixels)
		fPixels = (uint32_t*)malloc((size_t)width * height * 4);
}


Raster::Raster(int width, int height, int stride, uint32_t* pixels,
	bool hasAlpha, const std::shared_ptr<void>& owner)
	:
	fWidth(width),
	fHeight(height),
	fStride(stride),
	fPixels(pixels),
	fHasAlpha(hasAlpha),
	fOwnsPixels(false),
	fOwner(owner)
{
}


Raster::~Raster()
{
	if (fOwnsPixels)
		free(fPixels);
}


std::shared_ptr<Raster>
Raster::Clone() const
{
	MutableRasterRef copy = create_raster(fWidth, fHeight, fHasAlpha);
	if (copy == NULL)
		return copy;
	parallel_for(fHeight, 32, [&](int from, int to) {
		for (int y = from; y < to; y++)
			memcpy(copy->Row(y), Row(y), (size_t)fWidth * 4);
	});
	return copy;
}


MutableRasterRef
create_raster(int width, int height, bool hasAlpha)
{
	Raster* raster = new(std::nothrow) Raster(width, height, hasAlpha);
	if (raster == NULL || !raster->IsValid()) {
		delete raster;
		return MutableRasterRef();
	}
	return MutableRasterRef(raster);
}


// #pragma mark - Pyramid


// Averages 2 x 2 pixels, all channels at once. An odd last column or row
// counts twice.
static void
halve(const Raster& from, Raster& to)
{
	const int width = to.Width();
	const int fullWidth = from.Width() / 2;
	parallel_for(to.Height(), 16, [&](int first, int last) {
		for (int y = first; y < last; y++) {
			const uint32_t* a = from.Row(y * 2);
			const uint32_t* b = from.Row(std::min(y * 2 + 1,
				from.Height() - 1));
			uint32_t* out = to.Row(y);
			for (int x = 0; x < width; x++) {
				int left = x * 2;
				int right = x < fullWidth ? left + 1 : left;
				uint32_t even = (a[left] & 0x00ff00ff) + (a[right] & 0x00ff00ff)
					+ (b[left] & 0x00ff00ff) + (b[right] & 0x00ff00ff)
					+ 0x00020002;
				uint32_t odd = ((a[left] >> 8) & 0x00ff00ff)
					+ ((a[right] >> 8) & 0x00ff00ff)
					+ ((b[left] >> 8) & 0x00ff00ff)
					+ ((b[right] >> 8) & 0x00ff00ff) + 0x00020002;
				out[x] = ((even >> 2) & 0x00ff00ff)
					| ((odd << 6) & 0xff00ff00);
			}
		}
	});
}


Pyramid::Pyramid(const RasterRef& base)
	:
	fBase(base)
{
	RasterRef level = base;
	if (base->HasAlpha()) {
		MutableRasterRef premultiplied = create_raster(base->Width(),
			base->Height(), true);
		if (premultiplied == NULL)
			return;
		parallel_for(base->Height(), 32, [&](int from, int to) {
			for (int y = from; y < to; y++) {
				const uint32_t* in = base->Row(y);
				uint32_t* out = premultiplied->Row(y);
				for (int x = 0; x < base->Width(); x++)
					out[x] = premultiply(in[x]);
			}
		});
		level = premultiplied;
	}
	fLevels.push_back(level);

	while (level->Width() > 32 && level->Height() > 32) {
		MutableRasterRef half = create_raster((level->Width() + 1) / 2,
			(level->Height() + 1) / 2, base->HasAlpha());
		if (half == NULL)
			break;
		halve(*level, *half);
		fLevels.push_back(half);
		level = half;
	}
}


int
Pyramid::LevelFor(double scale) const
{
	int level = 0;
	// a little tolerance, so that exactly 50 % does not read level 0
	while (scale <= 0.5001 && level + 1 < CountLevels()) {
		scale *= 2;
		level++;
	}
	return level;
}
