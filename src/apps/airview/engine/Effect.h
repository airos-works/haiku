/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef EFFECT_H
#define EFFECT_H


#include "Distortion.h"
#include "Raster.h"


enum effect_type {
	kEffectNone = 0,
	kEffectBlur,
	kEffectSharpen,
	kEffectPixelate,
	kEffectBulge,
	kEffectSwirl,
	kEffectRipple,
	kEffectWave,
	kEffectLens,
	kEffectPerspective,
	kEffectPush
};


// A change of the pixels that is set up while its result is seen.
struct Effect {
	effect_type		type;
	double			strength;
		// 0 to 1; to -1 for those that also work the other way round
	double			size;
		// 0 to 1: how far it reaches, or how wide its waves are
	PixelRect		area;
		// where a blur, sharpening or pixelation applies
	Distortion		distortion;
		// for all others

					Effect();

	void			SetTo(effect_type type, const PixelRect& area, int width,
						int height);
	void			SetStrength(double strength);
	void			SetSize(double size);

	bool			IsDistortion() const { return type >= kEffectBulge; }
	bool			HasStrength() const;
	bool			HasSize() const;
	bool			WorksBothWays() const;
	bool			IsNeutral() const;

	double			Radius() const;
						// in image pixels: of a blur, or the size of the
						// squares
	bool			ApplyTo(Raster& pixels, const PixelRect& area,
						double scale) const;
						// not for distortions; the raster may be a picture
						// of the image in another scale
	MutableRasterRef Apply(const Raster& image) const;
};


#endif	// EFFECT_H
