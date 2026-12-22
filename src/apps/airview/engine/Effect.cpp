/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "Effect.h"

#include <math.h>

#include <algorithm>

#include "Filters.h"
#include "Render.h"


Effect::Effect()
	:
	type(kEffectNone),
	strength(0.5),
	size(0.5)
{
}


void
Effect::SetTo(effect_type newType, const PixelRect& newArea, int width,
	int height)
{
	type = newType;
	area = newArea;
	distortion.SetTo(IsDistortion()
		? (distortion_type)(type - kEffectBulge + kDistortBulge)
		: kDistortNone, width, height);
	strength = type == kEffectBlur ? 0.3 : 0.5;
	size = type == kEffectPush ? 0.25 : 0.5;
	if (IsDistortion() && type != kEffectPerspective
		&& type != kEffectLens && type != kEffectWave && type != kEffectPush
		&& !area.IsEmpty()) {
		// starts where something is selected
		distortion.centerX = (area.left + area.right) / 2.0;
		distortion.centerY = (area.top + area.bottom) / 2.0;
	}
	SetStrength(strength);
	SetSize(size);
}


void
Effect::SetStrength(double value)
{
	strength = value;
	distortion.amount = value;
}


void
Effect::SetSize(double value)
{
	size = value;
	double smaller = std::max(1, std::min(distortion.width,
		distortion.height));
	switch (type) {
		case kEffectBulge:
		case kEffectSwirl:
			distortion.radius = std::max(2.0, smaller * value * 0.9);
			break;
		case kEffectRipple:
			distortion.radius = std::max(2.0, smaller * 0.7);
			distortion.wavelength = std::max(4.0,
				smaller * (0.02 + 0.2 * value));
			break;
		case kEffectWave:
			distortion.wavelength = std::max(4.0,
				smaller * (0.03 + 0.5 * value));
			break;
		case kEffectPush:
			distortion.radius = std::max(4.0, smaller * (0.02 + 0.4 * value));
			break;
		default:
			break;
	}
}


bool
Effect::HasStrength() const
{
	return type != kEffectNone && type != kEffectPerspective
		&& type != kEffectPush;
}


bool
Effect::HasSize() const
{
	return type == kEffectBulge || type == kEffectSwirl
		|| type == kEffectRipple || type == kEffectWave
		|| type == kEffectPush;
}


bool
Effect::WorksBothWays() const
{
	return type == kEffectBulge || type == kEffectSwirl || type == kEffectLens;
}


bool
Effect::IsNeutral() const
{
	if (type == kEffectNone)
		return true;
	return IsDistortion() ? distortion.IsNeutral() : strength <= 0;
}


double
Effect::Radius() const
{
	double smaller = std::max(1, std::min(distortion.width,
		distortion.height));
	if (type == kEffectPixelate)
		return 2 + strength * strength * smaller * 0.12;
	return 1 + strength * strength * smaller * 0.12;
}


bool
Effect::ApplyTo(Raster& pixels, const PixelRect& where, double scale) const
{
	if (IsNeutral())
		return true;
	switch (type) {
		case kEffectBlur:
			return blur_area(pixels, where, Radius() * scale);
		case kEffectSharpen:
			return sharpen_area(pixels, where, strength * 2.5, 2.4 * scale);
		case kEffectPixelate:
			pixelate_area(pixels, where, Radius() * scale);
			return true;
		default:
			return true;
	}
}


MutableRasterRef
Effect::Apply(const Raster& image) const
{
	if (IsDistortion())
		return distort_raster(image, distortion);
	MutableRasterRef copy = image.Clone();
	if (copy != NULL && !ApplyTo(*copy, area.IsEmpty() ? copy->Bounds() : area,
			1))
		return MutableRasterRef();
	return copy;
}
