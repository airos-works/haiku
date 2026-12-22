/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef RASTER_H
#define RASTER_H


#include <stddef.h>
#include <stdint.h>

#include <memory>
#include <vector>


// The image engine uses nothing of the Be API, so that its tests run on the
// build machine (src/tests/apps/airview).


struct PixelRect {
	int			left;
	int			top;
	int			right;
	int			bottom;
		// right and bottom are exclusive

				PixelRect()
					: left(0), top(0), right(0), bottom(0) {}
				PixelRect(int left, int top, int right, int bottom)
					: left(left), top(top), right(right), bottom(bottom) {}

	int			Width() const { return right - left; }
	int			Height() const { return bottom - top; }
	bool		IsEmpty() const { return right <= left || bottom <= top; }
	PixelRect	Intersect(const PixelRect& other) const;
	PixelRect	Unite(const PixelRect& other) const;
};


// Pixels are 32 bits, 0xAARRGGBB in a native integer, B_RGBA32 in memory.
// Colors are not multiplied with alpha, except in the levels of a Pyramid.
class Raster {
public:
								Raster(int width, int height,
									bool hasAlpha = false);
								Raster(int width, int height, int stride,
									uint32_t* pixels, bool hasAlpha,
									const std::shared_ptr<void>& owner);
									// uses the pixels of somebody else, for
									// as long as it holds the owner
								~Raster();

			bool				IsValid() const { return fPixels != NULL; }
			int					Width() const { return fWidth; }
			int					Height() const { return fHeight; }
			int					Stride() const { return fStride; }
									// in pixels
			bool				HasAlpha() const { return fHasAlpha; }
			void				SetHasAlpha(bool alpha) { fHasAlpha = alpha; }
									// without it the alpha bytes mean nothing
			PixelRect			Bounds() const
									{ return PixelRect(0, 0, fWidth, fHeight); }
			size_t				Bytes() const
									{ return (size_t)fStride * fHeight * 4; }

			uint32_t*			Row(int y)
									{ return fPixels + (size_t)y * fStride; }
			const uint32_t*		Row(int y) const
									{ return fPixels + (size_t)y * fStride; }
			uint32_t			PixelAt(int x, int y) const
									{ return fHasAlpha ? Row(y)[x]
										: Row(y)[x] | 0xff000000; }

			std::shared_ptr<Raster> Clone() const;
									// NULL when there is no memory

private:
								Raster(const Raster&);
			Raster&				operator=(const Raster&);

			int					fWidth;
			int					fHeight;
			int					fStride;
			uint32_t*			fPixels;
			bool				fHasAlpha;
			bool				fOwnsPixels;
			std::shared_ptr<void> fOwner;
};

typedef std::shared_ptr<const Raster> RasterRef;
typedef std::shared_ptr<Raster> MutableRasterRef;


// NULL when there is not enough memory for it
MutableRasterRef create_raster(int width, int height, bool hasAlpha);


// The image at its size and at halves of it, down to a few pixels, to draw
// from when it is shown smaller than it is. Levels of an image with alpha
// hold premultiplied colors.
class Pyramid {
public:
								Pyramid(const RasterRef& base);

			bool				IsValid() const { return !fLevels.empty(); }
			int					Width() const { return fBase->Width(); }
			int					Height() const { return fBase->Height(); }
			bool				HasAlpha() const { return fBase->HasAlpha(); }
			const RasterRef&	Base() const { return fBase; }
			int					CountLevels() const
									{ return (int)fLevels.size(); }
			const Raster&		Level(int index) const
									{ return *fLevels[index]; }
			int					LevelFor(double scale) const;
									// the smallest that has every pixel the
									// scale can show

private:
			RasterRef			fBase;
			std::vector<RasterRef> fLevels;
};

typedef std::shared_ptr<const Pyramid> PyramidRef;


// #pragma mark - pixel arithmetic


static inline int
clamp_byte(int value)
{
	return value < 0 ? 0 : value > 255 ? 255 : value;
}


static inline uint32_t
make_pixel(int red, int green, int blue, int alpha = 255)
{
	return ((uint32_t)alpha << 24) | ((uint32_t)red << 16)
		| ((uint32_t)green << 8) | (uint32_t)blue;
}


// value * alpha / 255, rounded, for all four bytes
static inline uint32_t
scale_pixel(uint32_t pixel, uint32_t alpha)
{
	uint32_t a = (pixel & 0x00ff00ff) * alpha + 0x00800080;
	a = ((a + ((a >> 8) & 0x00ff00ff)) >> 8) & 0x00ff00ff;
	uint32_t b = ((pixel >> 8) & 0x00ff00ff) * alpha + 0x00800080;
	b = (b + ((b >> 8) & 0x00ff00ff)) & 0xff00ff00;
	return a | b;
}


static inline uint32_t
premultiply(uint32_t pixel)
{
	uint32_t alpha = pixel >> 24;
	if (alpha == 255)
		return pixel;
	return (scale_pixel(pixel, alpha) & 0x00ffffff) | (alpha << 24);
}


static inline uint32_t
unpremultiply(uint32_t pixel)
{
	uint32_t alpha = pixel >> 24;
	if (alpha == 255 || alpha == 0)
		return pixel;
	uint32_t red = (((pixel >> 16) & 0xff) * 255 + alpha / 2) / alpha;
	uint32_t green = (((pixel >> 8) & 0xff) * 255 + alpha / 2) / alpha;
	uint32_t blue = ((pixel & 0xff) * 255 + alpha / 2) / alpha;
	return (alpha << 24) | (red > 255 ? 255 : red) << 16
		| (green > 255 ? 255 : green) << 8 | (blue > 255 ? 255 : blue);
}


// a premultiplied color over one that may be translucent, premultiplied too
static inline uint32_t
over_premultiplied(uint32_t source, uint32_t below)
{
	return source + scale_pixel(below, 255 - (source >> 24));
}


// Mixes a straight color with the given coverage into a straight pixel.
static inline uint32_t
blend_straight(uint32_t below, uint32_t color, uint32_t alpha)
{
	if (alpha == 0)
		return below;
	if (alpha == 255)
		return color | 0xff000000;
	if ((below >> 24) == 255) {
		return scale_pixel(color | 0xff000000, alpha)
			+ scale_pixel(below, 255 - alpha);
	}
	return unpremultiply(over_premultiplied(
		(scale_pixel(color, alpha) & 0x00ffffff) | (alpha << 24),
		premultiply(below)));
}


// from towards to, amount 0 to 256
static inline uint32_t
mix_pixels(uint32_t from, uint32_t to, uint32_t amount)
{
	uint32_t inverse = 256 - amount;
	uint32_t a = (((from & 0x00ff00ff) * inverse + (to & 0x00ff00ff) * amount)
		>> 8) & 0x00ff00ff;
	uint32_t b = (((from >> 8) & 0x00ff00ff) * inverse
		+ ((to >> 8) & 0x00ff00ff) * amount) & 0xff00ff00;
	return a | b;
}


static inline int
pixel_luma(uint32_t pixel)
{
	return (((pixel >> 16) & 0xff) * 54 + ((pixel >> 8) & 0xff) * 183
		+ (pixel & 0xff) * 19) >> 8;
}


#endif	// RASTER_H
