/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "FingerprintView.h"

#include <ControlLook.h>
#include <InterfaceDefs.h>


struct Ridge {
	// in icon units (64 across): an inverted U around (32, 30)
	float	rx;
	float	ry;
	float	leftLeg;
	float	rightLeg;
};

// the same ridges as the server's and the preferences' icon
static const Ridge kRidges[] = {
	{ 2.0f, 2.5f, 11.0f, 3.0f },
	{ 6.5f, 7.0f, 7.0f, 13.0f },
	{ 11.0f, 11.5f, 14.0f, 8.0f },
	{ 15.5f, 16.0f, 6.0f, 15.0f },
	{ 20.0f, 20.5f, 11.0f, 4.0f }
};


FingerprintView::FingerprintView(float size)
	:
	BView("fingerprint", B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE),
	fSize(size),
	fState(kIdle),
	fDone(0),
	fTotal(0)
{
	SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
}


void
FingerprintView::SetState(state newState)
{
	if (newState == fState)
		return;
	fState = newState;
	Invalidate();
}


void
FingerprintView::SetProgress(int32 done, int32 total)
{
	if (done == fDone && total == fTotal)
		return;
	fDone = done;
	fTotal = total;
	Invalidate();
}


rgb_color
FingerprintView::_Color() const
{
	switch (fState) {
		case kWaiting:
		case kFingerDown:
			return ui_color(B_CONTROL_HIGHLIGHT_COLOR);
		case kMatched:
			return ui_color(B_SUCCESS_COLOR);
		case kFailed:
			return ui_color(B_FAILURE_COLOR);
		case kIdle:
		default:
			return tint_color(ui_color(B_PANEL_TEXT_COLOR), B_LIGHTEN_1_TINT);
	}
}


void
FingerprintView::Draw(BRect updateRect)
{
	BRect bounds = Bounds();
	float side = min_c(bounds.Width(), bounds.Height());
	float scale = side / 48.0f;
		// the ridges span about 41 by 36 icon units
	BPoint center(bounds.left + bounds.Width() / 2,
		bounds.top + bounds.Height() / 2 + 2.75f * scale);
		// the ridges run from 20.5 units above it to 15 below

	SetDrawingMode(B_OP_ALPHA);
	SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
	SetLineMode(B_ROUND_CAP, B_ROUND_JOIN);
	SetPenSize(max_c(1.5f, 2.6f * scale));

	rgb_color active = _Color();
	rgb_color faint = tint_color(ui_color(B_PANEL_BACKGROUND_COLOR),
		B_DARKEN_2_TINT);
	if (fState == kFingerDown) {
		// a finger on the reader: a glow behind the ridges
		rgb_color glow = active;
		glow.alpha = 50;
		SetHighColor(glow);
		FillEllipse(center - BPoint(0, 2.75f * scale), 23 * scale, 23 * scale);
	}

	int32 count = B_COUNT_OF(kRidges);
	int32 lit = fTotal <= 0 ? count : (fDone * count + fTotal - 1) / fTotal;
	for (int32 i = 0; i < count; i++) {
		const Ridge& ridge = kRidges[i];
		SetHighColor(i < lit ? active : faint);
		float rx = ridge.rx * scale;
		float ry = ridge.ry * scale;
		StrokeArc(center, rx, ry, 0, 180);
		if (ridge.leftLeg > 0) {
			StrokeLine(center + BPoint(-rx, 0),
				center + BPoint(-rx, ridge.leftLeg * scale));
		}
		if (ridge.rightLeg > 0) {
			StrokeLine(center + BPoint(rx, 0),
				center + BPoint(rx, ridge.rightLeg * scale));
		}
	}
}


BSize
FingerprintView::MinSize()
{
	return BSize(fSize, fSize);
}


BSize
FingerprintView::MaxSize()
{
	return BSize(fSize, fSize);
}


BSize
FingerprintView::PreferredSize()
{
	return BSize(fSize, fSize);
}
