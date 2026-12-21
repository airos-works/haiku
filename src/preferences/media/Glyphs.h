/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef GLYPHS_H
#define GLYPHS_H


#include <Rect.h>


class BBitmap;
class BView;


enum glyph_kind {
	// what the system does with sound and video, each in a color of its own
	GLYPH_OUTPUT,
	GLYPH_INPUT,
	GLYPH_MIXER,
	GLYPH_MIDI,
	GLYPH_CAMERA,
	GLYPH_WARNING,

	// single devices, all in gray
	GLYPH_DEVICE_SPEAKER,
	GLYPH_DEVICE_SOUND_CARD,
	GLYPH_DEVICE_MICROPHONE,
	GLYPH_DEVICE_WEBCAM,
	GLYPH_DEVICE_DISPLAY,

	GLYPH_COUNT
};


/*!	The width of a badge that is \a size wide with the default font. It is a
	multiple of 4, so that it covers whole pixels at every display scale.
*/
float glyph_size(float size);

//! Draws the badge \a kind into the left top of \a frame.
void draw_glyph_badge(BView* view, BRect frame, glyph_kind kind);

//! The badge as a bitmap of \a size pixels, for icon places.
BBitmap* make_glyph_bitmap(glyph_kind kind, float size);


#endif	// GLYPHS_H
