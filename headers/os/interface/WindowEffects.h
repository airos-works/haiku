/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef _WINDOW_EFFECTS_H
#define _WINDOW_EFFECTS_H

#include <Rect.h>


class BWindow;


// Row-major affine transform on straight, normalized RGB. Alpha is unchanged.
// A row's three absolute weights may sum to at most 4, its bias is in [-2, 2].
struct window_color_matrix {
	float values[3][4];

	window_color_matrix()
	{
		for (int i = 0; i < 3; i++) {
			for (int j = 0; j < 4; j++)
				values[i][j] = i == j ? 1 : 0;
		}
	}

	static window_color_matrix Gain(float gain, float bias = 0)
	{
		window_color_matrix result;
		for (int i = 0; i < 3; i++) {
			result.values[i][i] = gain;
			result.values[i][3] = bias;
		}
		return result;
	}

	static window_color_matrix Contrast(float contrast)
	{
		return Gain(contrast, (1 - contrast) * 0.5f);
	}

	static window_color_matrix Saturation(float saturation)
	{
		const float luma[] = {0.2126f, 0.7152f, 0.0722f};
		window_color_matrix result;
		for (int i = 0; i < 3; i++) {
			for (int j = 0; j < 3; j++)
				result.values[i][j] = luma[j] * (1 - saturation);
			result.values[i][i] += saturation;
		}
		return result;
	}
};


// Inclusive window-local rectangles. With a duration (up to 10 seconds),
// interpolate both the rectangle and the matrix from their initial values.
// A zero duration installs the final values immediately.
struct window_effect {
	BRect				frame;
	window_color_matrix	color;
	BRect				initialFrame;
	window_color_matrix	initialColor;
	bigtime_t			duration;

	window_effect()
		:
		duration(0)
	{
	}
};


enum { B_MAX_WINDOW_EFFECTS = 4 };


// Atomically replace the window's presentation effects. Overlaps compose in
// array order with a single final clamp. Pass NULL, 0 to remove all effects.
// Returns B_NOT_SUPPORTED on a non-composited desktop.
extern "C" status_t set_window_effects(BWindow* window,
	const window_effect* effects, int32 count);

#endif
