/*
 * Copyright 2026, air/OS.
 * Copyright 2026 Renku Mobile contributors.
 * Distributed under the terms of the MIT License.
 */


#include "Glyphs.h"

#include <MobileKit.h>
#include <View.h>

#include <algorithm>
#include <math.h>


namespace {

struct Pen {
	BView*	view;
	BRect	box;
	float	size;

	BPoint P(float x, float y) const
	{
		return BPoint(box.left + x * box.Width(), box.top + y * box.Height());
	}

	float L(float length) const { return length * box.Width(); }

	void Line(float x1, float y1, float x2, float y2) const
	{
		view->StrokeLine(P(x1, y1), P(x2, y2));
	}

	BRect R(float l, float t, float r, float b) const
	{
		return BRect(P(l, t), P(r, b));
	}
};

}	// namespace


void
draw_glyph(BView* view, Glyph glyph, BRect frame, rgb_color color, float level)
{
	// Square it up and centre it.
	float side = std::min(frame.Width(), frame.Height());
	BRect box(0, 0, side, side);
	box.OffsetTo(frame.left + (frame.Width() - side) / 2,
		frame.top + (frame.Height() - side) / 2);

	Pen pen = { view, box, std::max(1.5f, roundf(side / 11)) };

	view->PushState();
	view->SetHighColor(color);
	view->SetPenSize(pen.size);
	view->SetLineMode(B_ROUND_CAP, B_ROUND_JOIN);
	view->SetDrawingMode(B_OP_OVER);

	switch (glyph) {
		case kGlyphBrightness:
			view->StrokeEllipse(pen.R(0.28f, 0.28f, 0.72f, 0.72f));
			for (int i = 0; i < 8; i++) {
				float x = cosf(i * M_PI / 4);
				float y = sinf(i * M_PI / 4);
				pen.Line(0.5f + x * 0.36f, 0.5f + y * 0.36f,
					0.5f + x * 0.46f, 0.5f + y * 0.46f);
			}
			break;

		case kGlyphRotationLock:
			view->StrokeArc(pen.R(0.06f, 0.06f, 0.92f, 0.92f), 30, 285);
			pen.Line(0.9f, 0.17f, 0.9f, 0.35f);
			pen.Line(0.9f, 0.35f, 0.71f, 0.35f);
			view->StrokeRoundRect(pen.R(0.36f, 0.30f, 0.63f, 0.61f), 2, 2);
			view->FillRect(pen.R(0.30f, 0.48f, 0.68f, 0.73f));
			break;
		case kGlyphWifi:
		case kGlyphWifiOff:
		{
			BPoint base = pen.P(0.5f, 0.76f);
			view->SetDrawingMode(B_OP_ALPHA);
			int32 bars = lroundf(level * 4);
			rgb_color dim = color;
			dim.alpha = 70;
			for (int i = 1; i <= 3; i++) {
				view->SetHighColor(glyph == kGlyphWifi && i >= bars ? dim : color);
				float r = pen.L(0.17f * i);
				view->StrokeArc(base, r, r, 45, 90);
			}
			view->SetHighColor(color);
			view->FillEllipse(base, pen.size * 0.9f, pen.size * 0.9f);
			if (glyph == kGlyphWifiOff)
				pen.Line(0.15f, 0.15f, 0.85f, 0.85f);
			break;
		}

		case kGlyphWired:
			view->StrokeRoundRect(pen.R(0.2f, 0.12f, 0.8f, 0.52f), pen.L(0.05f),
				pen.L(0.05f));
			pen.Line(0.5f, 0.52f, 0.5f, 0.7f);
			pen.Line(0.18f, 0.7f, 0.82f, 0.7f);
			pen.Line(0.18f, 0.7f, 0.18f, 0.86f);
			pen.Line(0.82f, 0.7f, 0.82f, 0.86f);
			break;

		case kGlyphBattery:
		case kGlyphCharging:
		{
			BRect body = pen.R(0.12f, 0.3f, 0.8f, 0.7f);
			view->StrokeRoundRect(body, pen.L(0.06f), pen.L(0.06f));
			view->FillRect(pen.R(0.83f, 0.42f, 0.9f, 0.58f));
			BRect fill = body.InsetByCopy(pen.size * 1.5f, pen.size * 1.5f);
			fill.right = fill.left + fill.Width() * std::clamp(level, 0.0f, 1.0f);
			if (level < 0.15f)
				view->SetHighColor(237, 21, 21);
			view->FillRect(fill);
			if (glyph == kGlyphCharging) {
				BPoint bolt[] = { pen.P(0.56f, 0.08f), pen.P(0.30f, 0.54f),
					pen.P(0.48f, 0.54f), pen.P(0.40f, 0.92f),
					pen.P(0.68f, 0.43f), pen.P(0.50f, 0.43f) };
				view->SetHighColor(32, 54, 42);
				view->StrokePolygon(bolt, 6);
				view->SetHighColor(150, 245, 164);
				view->FillPolygon(bolt, 6);
			}
			break;
		}

		case kGlyphPlug:
			pen.Line(0.38f, 0.15f, 0.38f, 0.35f);
			pen.Line(0.62f, 0.15f, 0.62f, 0.35f);
			view->FillRoundRect(pen.R(0.25f, 0.35f, 0.75f, 0.6f), pen.L(0.08f),
				pen.L(0.08f));
			pen.Line(0.5f, 0.6f, 0.5f, 0.85f);
			break;

		case kGlyphTasks:
			BMobileKit::DrawGlyph(view, BMobileKit::B_GLYPH_PAGES, box, color);
			break;

		case kGlyphHome:
			BMobileKit::DrawGlyph(view, BMobileKit::B_GLYPH_HOME, box, color);
			break;

		case kGlyphClose:
			BMobileKit::DrawGlyph(view, BMobileKit::B_GLYPH_STOP, box, color);
			break;

		case kGlyphKeyboard:
			BMobileKit::DrawGlyph(view, BMobileKit::B_GLYPH_KEYBOARD, box, color);
			break;

		case kGlyphCamera:
			BMobileKit::DrawGlyph(view, BMobileKit::B_GLYPH_CAMERA, box, color);
			break;

		case kGlyphGear:
			BMobileKit::DrawGlyph(view, BMobileKit::B_GLYPH_SETTINGS, box, color);
			break;

		case kGlyphChevronUp:
			BMobileKit::DrawGlyph(view, BMobileKit::B_GLYPH_CHEVRON_UP, box, color);
			break;

		case kGlyphShift:
		{
			BPoint arrow[] = { pen.P(0.5f, 0.15f), pen.P(0.85f, 0.52f),
				pen.P(0.65f, 0.52f), pen.P(0.65f, 0.85f), pen.P(0.35f, 0.85f),
				pen.P(0.35f, 0.52f), pen.P(0.15f, 0.52f) };
			if (level > 0.5f)
				view->FillPolygon(arrow, 7);
			else
				view->StrokePolygon(arrow, 7);
			break;
		}

		case kGlyphBackspace:
		{
			BPoint key[] = { pen.P(0.08f, 0.5f), pen.P(0.32f, 0.22f),
				pen.P(0.92f, 0.22f), pen.P(0.92f, 0.78f), pen.P(0.32f, 0.78f) };
			view->StrokePolygon(key, 5);
			pen.Line(0.48f, 0.38f, 0.72f, 0.62f);
			pen.Line(0.72f, 0.38f, 0.48f, 0.62f);
			break;
		}

		case kGlyphReturn:
			pen.Line(0.82f, 0.2f, 0.82f, 0.6f);
			pen.Line(0.82f, 0.6f, 0.2f, 0.6f);
			pen.Line(0.2f, 0.6f, 0.38f, 0.42f);
			pen.Line(0.2f, 0.6f, 0.38f, 0.78f);
			break;

		case kGlyphGlobe:
			BMobileKit::DrawGlyph(view, BMobileKit::B_GLYPH_GLOBE, box, color);
			break;
	}

	view->PopState();
}
