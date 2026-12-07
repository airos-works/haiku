/*
 * Copyright 2025, haikuos_fixes contributors.
 * Distributed under the terms of the MIT License.
 */

/* Pointer quantization must happen after speed and acceleration. */
#ifndef POINTER_MATH_H
#define POINTER_MATH_H

#include <math.h>
#include <SupportDefs.h>

inline void
ComputeTouchpadPointer(float rawX, float rawY, int32 speed, int32 factor,
	int32& resultX, int32& resultY, float& remainderX, float& remainderY)
{
	float x = rawX * speed / 65536.0f;
	float y = rawY * speed / 65536.0f;
	double gain = 1.0 + sqrt(double(x) * x + double(y) * y) * factor / 524288.0;
	// The fractional remainder is distance already accelerated, not new input.
	x = x * gain + remainderX;
	y = y * gain + remainderY;
	resultX = int32(truncf(x));
	resultY = int32(truncf(y));
	remainderX = x - resultX;
	remainderY = y - resultY;
}

#endif
