/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef RENDER_H
#define RENDER_H


#include <functional>

#include "Distortion.h"
#include "Raster.h"


class Adjuster;


// Which part of an image is seen, and how large
struct Viewport {
	double		scale;
		// output pixels per image pixel
	double		left;
	double		top;
		// the point of the image at the left top corner of the output

				Viewport() : scale(1), left(0), top(0) {}

	double		ToImageX(double x) const { return left + x / scale; }
	double		ToImageY(double y) const { return top + y / scale; }
	double		FromImageX(double x) const { return (x - left) * scale; }
	double		FromImageY(double y) const { return (y - top) * scale; }
	PixelRect	ImageFrame(int width, int height) const;
					// where an image of that size is in the output, in whole
					// pixels
};


enum render_quality {
	kRenderPixels = 0,	// enlarged pixels stay squares
	kRenderFast,		// interpolated
	kRenderFine			// with a wider filter, for a picture at rest
};


struct RenderOptions {
	render_quality		quality;
	uint32_t			matte;
		// what is around the image, with its alpha
	uint32_t			checker[2];
		// what is behind a translucent image, in squares
	int					checkerSize;
	const Distortion*	distortion;
	const Adjuster*		adjuster;
	std::function<void(Raster& pixels, const PixelRect& area)> filter;
		// Called with the pixels of the image in their final size, before
		// they are adjusted. It must not touch anything outside the area.

						RenderOptions();
};


// Draws the image into the part of the output given by clip. The output is
// opaque where the image is.
void render_view(const Pyramid& image, const Viewport& view,
	const RenderOptions& options, Raster& output, const PixelRect& clip);

// The image in another size. Works on straight colors.
MutableRasterRef resize_raster(const Raster& from, int width, int height);

// The whole image, distorted, in its own size
MutableRasterRef distort_raster(const Raster& from,
	const Distortion& distortion);


#endif	// RENDER_H
