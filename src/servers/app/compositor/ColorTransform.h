/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef COMPOSITOR_COLOR_TRANSFORM_H
#define COMPOSITOR_COLOR_TRANSFORM_H

#include <stdint.h>


// The same three signed Q12 rows go into Vulkan push constants, GLES
// uniforms and CPU bands. Bias is already in 8-bit units. Four successive
// row norms <= 4 and biases <= 2 fit in signed 32 bits even before clamping.
struct ColorTransform {
	int32_t rows[3][4];
	uint32_t enabled;

	uint32_t Apply(uint32_t pixel) const
	{
		int32_t r = (pixel >> 16) & 255, g = (pixel >> 8) & 255, b = pixel & 255;
		uint32_t result = pixel & 0xff000000;
		for (int i = 0; i < 3; i++) {
			const int32_t* m = rows[i];
			int32_t v = (m[0] * r + m[1] * g + m[2] * b + m[3] + 2048) >> 12;
			result |= uint32_t(v < 0 ? 0 : v > 255 ? 255 : v) << (16 - 8 * i);
		}
		return result;
	}
};

#endif
