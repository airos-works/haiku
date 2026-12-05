/*
 * Copyright 2026, air/OS.
 * Copyright 2026 Renku Mobile contributors.
 * Distributed under the terms of the MIT License.
 */


#include "Theme.h"

#include <Font.h>
#include <String.h>
#include <View.h>

#include <algorithm>


float
Theme::Scale()
{
	static float sScale = 0;
	if (sScale == 0)
		sScale = std::max(0.6f, be_plain_font->Size() / 12.0f * 0.8f);
	return sScale;
}


int32
Theme::GridColumns(float width)
{
	return std::clamp((int32)(width / S(165)), (int32)3, (int32)8);
}


void
Theme::DrawBadge(BView* view, const BString& label, BPoint corner, float maxWidth)
{
	if (label.IsEmpty())
		return;
	// a red badge on the top right corner of the icon
	BFont bold(be_bold_font);
	bold.SetSize(F(15));
	bold.SetFlags(B_FORCE_ANTIALIASING);
	BString text(label);
	bold.TruncateString(&text, B_TRUNCATE_END, maxWidth);
	float height = S(26);
	float width = std::max(height, bold.StringWidth(text.String()) + S(14));
	BRect badge(corner.x - width, corner.y, corner.x, corner.y + height - 1);
	view->PushState();
	view->SetDrawingMode(B_OP_ALPHA);
	view->SetHighColor(255, 255, 255);
	view->FillRoundRect(badge.InsetByCopy(-S(2), -S(2)), height / 2 + S(2),
		height / 2 + S(2));
	view->SetHighColor(220, 40, 34);
	view->FillRoundRect(badge, height / 2, height / 2);
	view->SetFont(&bold);
	font_height metrics;
	bold.GetHeight(&metrics);
	view->SetHighColor(255, 255, 255);
	view->DrawString(text.String(), BPoint(badge.left
			+ floorf((badge.Width() - bold.StringWidth(text.String())) / 2),
		badge.top + floorf((badge.Height() + metrics.ascent
			- metrics.descent) / 2)));
	view->PopState();
}
