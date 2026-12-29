/*
 * Copyright 2006, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 */
#ifndef SERVER_READ_ONLY_MEMORY_H
#define SERVER_READ_ONLY_MEMORY_H


#include <GraphicsDefs.h>
#include <InterfaceDefs.h>


// Update kColorWhichLastContinuous with the largest color constant which
// leaves no gaps in the color_which integer values.
static const int32 kColorWhichLastContinuous = B_STATUS_BAR_COLOR;
static const int32 kColorWhichCount = kColorWhichLastContinuous + 3;
	// + 1 for index-offset, + 2 for B_SUCCESS_COLOR, B_FAILURE_COLOR


struct server_read_only_memory {
	color_map	colormap;
	rgb_color	colors[kColorWhichCount];
	float		device_scale;
		// frame buffer pixels per logical pixel, see BScreen::DeviceScale()
	bool		dark_mode;
		// the dark palette is in use, see ui_dark_mode()
	uint8		ui_theme;
		// Occupies padding so font_generation stays at its existing offset.
	int32		font_generation;
		// Changes whenever the width of a string in some font, size and
		// spacing may have: fonts were installed or removed, the hinting
		// or anti-aliasing settings or the render scale changed. What the
		// Interface Kit remembers of widths (BFont::StringWidth()) is good
		// for as long as this stays the same. 0: not maintained (an older
		// app_server), nothing is to be remembered.
};


static inline int32
color_which_to_index(color_which which)
{
	if (which <= kColorWhichCount - 3)
		return which - 1;
	if (which >= B_SUCCESS_COLOR && which <= B_FAILURE_COLOR)
		return which - B_SUCCESS_COLOR + kColorWhichCount - 3;

	return -1;
}


static inline color_which
index_to_color_which(int32 index)
{
	if (index >= 0 && index < kColorWhichCount) {
		if ((color_which)index < kColorWhichCount - 3)
			return (color_which)(index + 1);
		else {
			return (color_which)(index + B_SUCCESS_COLOR
				- kColorWhichCount + 3);
		}
	}

	return (color_which)-1;
}

#endif	/* SERVER_READ_ONLY_MEMORY_H */
