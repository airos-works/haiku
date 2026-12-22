/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef FILTERS_H
#define FILTERS_H


#include "Raster.h"


// What the light and color controls say. All but exposure and sharpness run
// from -1 to 1, with 0 for no change.
struct Adjustments {
	float		exposure;
		// in stops, -2 to 2
	float		contrast;
	float		highlights;
	float		shadows;
	float		whites;
	float		blacks;
	float		saturation;
	float		warmth;
	float		tint;
		// from green to magenta
	float		sharpness;
		// 0 to 1

				Adjustments();

	bool		HasColorChange() const;
	bool		IsNeutral() const
					{ return !HasColorChange() && sharpness == 0; }
	bool		operator==(const Adjustments& other) const;
};


// Applies adjustments pixel by pixel, so that it can run on what is on screen
// while the controls move, and on the image in the end.
class Adjuster {
public:
								Adjuster(const Adjustments& adjustments);

			void				Apply(uint32_t* pixels, int count) const;
									// straight colors; keeps the alpha
			void				Apply(Raster& raster,
									const PixelRect& area) const;

private:
			uint8_t				fCurves[3][256];
				// red, green, blue
			int					fSaturation;
				// 256 for no change
};


// The adjustments that bring out what is in a picture: they spread its tones
// over the whole range, lift a dark one, and take out a color cast.
Adjustments auto_enhance(const Pyramid& image);


// All filters change the area of the raster in place, and expect straight
// colors. They return false when there is not enough memory.
bool blur_area(Raster& raster, const PixelRect& area, double radius);
bool sharpen_area(Raster& raster, const PixelRect& area, double amount,
	double radius);
void pixelate_area(Raster& raster, const PixelRect& area, double blockSize);
	// the squares start at the left top corner of the area, also when that
	// is outside of the raster


enum turn {
	kTurnRight = 0,		// 90° clockwise
	kTurnLeft,
	kTurnAround,		// 180°
	kFlipHorizontal,	// left becomes right
	kFlipVertical
};

MutableRasterRef turn_raster(const Raster& from, turn what);
MutableRasterRef crop_raster(const Raster& from, const PixelRect& area);
	// what is asked for beyond the edges is left out


#endif	// FILTERS_H
