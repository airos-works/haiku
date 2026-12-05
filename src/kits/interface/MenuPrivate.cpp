/*
 * Copyright 2001-2009, Haiku, Inc.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Stefano Ceccherini (stefano.ceccherini@gmail.com)
 */

#include <MenuPrivate.h>

#include <math.h>


namespace BPrivate {


MenuPrivate::MenuPrivate(BMenu* menu)
	:
	fMenu(menu)
{
}


menu_layout
MenuPrivate::Layout() const
{
	return fMenu->Layout();
}


void
MenuPrivate::SetLayout(menu_layout layout)
{
	fMenu->fLayout = layout;
}


void
MenuPrivate::ItemMarked(BMenuItem* item)
{
	fMenu->_ItemMarked(item);
}


void
MenuPrivate::CacheFontInfo()
{
	fMenu->_CacheFontInfo();
}


float
MenuPrivate::FontHeight() const
{
	return fMenu->fFontHeight;
}


float
MenuPrivate::Ascent() const
{
	return fMenu->fAscent;
}


BRect
MenuPrivate::Padding() const
{
	return fMenu->fPad;
}


void
MenuPrivate::GetItemMargins(float* left, float* top, float* right,
	float* bottom) const
{
	fMenu->GetItemMargins(left, top, right, bottom);
}


void
MenuPrivate::SetItemMargins(float left, float top, float right, float bottom)
{
	fMenu->SetItemMargins(left, top, right, bottom);
}


int
MenuPrivate::State(BMenuItem** item) const
{
	return fMenu->_State(item);
}


void
MenuPrivate::Install(BWindow* window)
{
	fMenu->_Install(window);
}


void
MenuPrivate::Uninstall()
{
	fMenu->_Uninstall();
}


void
MenuPrivate::SetSuper(BMenu* menu)
{
	fMenu->fSuper = menu;
}


void
MenuPrivate::SetSuperItem(BMenuItem* item)
{
	fMenu->fSuperitem = item;
}


void
MenuPrivate::InvokeItem(BMenuItem* item, bool now)
{
	fMenu->_InvokeItem(item, now);
}


void
MenuPrivate::QuitTracking(bool thisMenuOnly)
{
	fMenu->_QuitTracking(thisMenuOnly);
}


static const char*
modifier_label(uint32 key, const char* fallback)
{
	switch (key) {
		case 0x5c:
		case 0x60:
			return "Ctrl";
		case 0x5d:
		case 0x5f:
			return "Alt";
		case 0x66:
		case 0x67:
			return "Opt";
		default:
			return fallback;
	}
}


float
MenuPrivate::LayoutShortcutModifiers(uint32 modifiers, BFont font,
	const BPoint* rightCenter)
{
	if (modifiers == 0)
		return 0;

	const struct {
		uint32 modifier;
		const char* label;
	} keys[] = {
		{ B_COMMAND_KEY, modifier_label(BMenu::sCommandKey, "Alt") },
		{ B_CONTROL_KEY, modifier_label(BMenu::sControlKey, "Ctrl") },
		{ B_OPTION_KEY, modifier_label(BMenu::sOptionKey, "Alt") },
		{ B_SHIFT_KEY, "Shift" }
	};

	const float menuFontSize = font.Size();
	const float fontScale = 0.75f;
	font.SetSize(menuFontSize * fontScale);
	const float padding = ceilf(font.Size() / 4);
	const float ascent = fMenu->fAscent * fontScale;
	const float height = ceilf(ascent + fMenu->fDescent * fontScale) + 2;
	float width = 0;
	if (rightCenter != NULL) {
		fMenu->PushState();
		fMenu->SetFont(&font, B_FONT_SIZE);
		fMenu->SetDrawingMode(B_OP_OVER);
		fMenu->SetPenSize(1);
	}

	for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		if ((modifiers & keys[i].modifier) == 0)
			continue;

		const float keyWidth = ceilf(font.StringWidth(keys[i].label)) + 2 * padding;
		width += keyWidth;
		if (rightCenter != NULL) {
			float left = rightCenter->x - width;
			float top = roundf(rightCenter->y - (height - 1) / 2);
			BRect frame(left, top, left + keyWidth - 1, top + height - 1);
			fMenu->StrokeRoundRect(frame, 2, 2);
			fMenu->DrawString(keys[i].label,
				BPoint(left + padding, top + 1 + ascent));
		}
		width += 1;
	}

	if (rightCenter != NULL) {
		fMenu->PopState();
		// The next item's GetFontHeight() reads the view's cached font.
		// PopState() restores the server state but invalidates that cache.
		font.SetSize(menuFontSize);
		fMenu->SetFont(&font, B_FONT_SIZE);
	}
	return width;
}


}	// namespace BPrivate
