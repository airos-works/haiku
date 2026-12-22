/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "Glyphs.h"

#include <algorithm>
#include <map>
#include <math.h>

#include <Application.h>
#include <Bitmap.h>
#include <IconUtils.h>
#include <Resources.h>
#include <View.h>


// The badges are vector icons in Icons.rdef, made from the drawings in icons/
// with the airos-icons skill (github.com/airos-works/airos-skills).
static const char* const kGlyphNames[GLYPH_COUNT] = {
	"output",
	"input",
	"mixer",
	"midi",
	"camera",
	"warning",
	"device-speaker",
	"device-sound-card",
	"device-microphone",
	"device-webcam",
	"device-display"
};


float
glyph_size(float size)
{
	float scale = std::max(1.0f, be_plain_font->Size() / 12);
	return roundf(size * scale / 4) * 4;
}


void
draw_glyph_badge(BView* view, BRect frame, glyph_kind kind)
{
	// Only the window thread draws. The bitmaps are few and small, and live
	// as long as the program.
	static std::map<std::pair<int, int>, BBitmap*> sBadges;

	int size = (int)std::min(frame.Width(), frame.Height()) + 1;
	std::pair<int, int> key(kind, size);
	if (sBadges.find(key) == sBadges.end())
		sBadges[key] = make_glyph_bitmap(kind, size);
	BBitmap* badge = sBadges[key];
	if (badge == NULL)
		return;

	view->PushState();
	view->SetDrawingMode(B_OP_ALPHA);
	view->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
	view->DrawBitmap(badge, frame.LeftTop());
	view->PopState();
}


BBitmap*
make_glyph_bitmap(glyph_kind kind, float size)
{
	size_t length;
	const void* data = be_app->AppResources()->LoadResource(
		B_VECTOR_ICON_TYPE, kGlyphNames[kind], &length);
	if (data == NULL)
		return NULL;

	// The pixels must stay as GetVectorIcon() leaves them: then app_server
	// draws the icon anew at the density of the display.
	BBitmap* bitmap = new BBitmap(BRect(0, 0, size - 1, size - 1), 0,
		B_RGBA32);
	if (bitmap->InitCheck() != B_OK || BIconUtils::GetVectorIcon(
			(const uint8*)data, length, bitmap) != B_OK) {
		delete bitmap;
		return NULL;
	}
	return bitmap;
}
