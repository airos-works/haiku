/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */

/*	The touch layout of the Appearance preferences, for air/OS Mobile, after
	the iPhone's Settings: Fonts, Colors, Look and feel and Antialiasing as
	sections (a column on the left on a tablet, pages to drill into on a
	phone), with Revert and Defaults. Fonts have a sample, their size and
	their family and style as lists of choices; colours a palette to tap;
	the rest are the desktop menus' choices. Every row goes through the
	desktop tabs' controls, which apply as they do on the desktop.
*/


#include "AppearanceWindow.h"

#include <Bitmap.h>
#include <Catalog.h>
#include <ListItem.h>
#include <MenuItem.h>
#include <PopUpMenu.h>

#include <stdio.h>
#include <stdlib.h>

#include "AntialiasingSettingsView.h"
#include "ColorsView.h"
#include "FontSelectionView.h"
#include "FontView.h"
#include "LookAndFeelSettingsView.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "AppearanceMobile"


using namespace BMobilePreferences;
using BMobileKit::TargetSize;


static const uint32 kMobileOpen = 'maOp';		// "page", "title"
static const uint32 kMobileMenu = 'maMn';		// "menu", "item", "back"
static const uint32 kMobileSize = 'maSz';		// "font", "size"
static const uint32 kMobileAutoColors = 'maAu';
static const uint32 kMobileColor = 'maCl';		// "which", "color"
static const uint32 kMobileArrows = 'maAr';		// "double"
static const uint32 kMobileWeight = 'maWt';		// "value"

static const struct {
	const char* name;
	const char* label;
} kFonts[] = {
	{ "plain", B_TRANSLATE_MARK("Plain font") },
	{ "bold", B_TRANSLATE_MARK("Bold font") },
	{ "fixed", B_TRANSLATE_MARK("Fixed font") },
	{ "menu", B_TRANSLATE_MARK("Menu font") }
};

static const int32 kFontSizes[] = {
	9, 10, 11, 12, 13, 14, 15, 16, 18, 20, 22, 24, 28, 32
};

static const int32 kAverageWeights[] = { 0, 40, 80, 120, 160, 200, 255 };


static BString
font_description(const BFont& font)
{
	font_family family;
	font_style style;
	font.GetFamilyAndStyle(&family, &style);
	BString text;
	text.SetToFormat(B_TRANSLATE("%s %s, %d pt"), family, style,
		(int)font.Size());
	return text;
}


/*!	A square of `color` with a thin edge, for the rows of the colour list. */
static BBitmap*
swatch_bitmap(rgb_color color)
{
	int32 size = (int32)ceilf(be_plain_font->Size() * 2.2f);
	BBitmap* bitmap = new BBitmap(BRect(0, 0, size - 1, size - 1), B_RGBA32);
	uint8* bits = (uint8*)bitmap->Bits();
	int32 stride = bitmap->BytesPerRow();
	rgb_color edge = tint_color(color, color.IsDark() ? 0.6f : 1.4f);
	for (int32 y = 0; y < size; y++) {
		uint8* pixel = bits + y * stride;
		for (int32 x = 0; x < size; x++, pixel += 4) {
			bool border = x == 0 || y == 0 || x == size - 1 || y == size - 1;
			rgb_color c = border ? edge : color;
			pixel[0] = c.blue;
			pixel[1] = c.green;
			pixel[2] = c.red;
			pixel[3] = 255;
		}
	}
	return bitmap;
}


namespace {


/*!	A row with a line of text in a font, to show what the font looks like. */
class FontSampleRow : public BListItem {
public:
	FontSampleRow(const BFont& font)
		:
		fFont(font)
	{
	}

	virtual void Update(BView* owner, const BFont* font)
	{
		BListItem::Update(owner, font);
		font_height height;
		fFont.GetHeight(&height);
		SetHeight(std::max(TargetSize() * 1.6f,
			ceilf((height.ascent + height.descent) * 2.4f)));
	}

	virtual void DrawItem(BView* owner, BRect frame, bool complete)
	{
		owner->PushState();
		owner->SetHighUIColor(B_LIST_BACKGROUND_COLOR);
		owner->FillRect(frame);
		owner->SetFont(&fFont);
		font_height height;
		fFont.GetHeight(&height);
		owner->SetHighUIColor(B_LIST_ITEM_TEXT_COLOR);
		owner->SetLowUIColor(B_LIST_BACKGROUND_COLOR);
		BString text(B_TRANSLATE("The quick brown fox jumps over the lazy "
			"dog"));
		fFont.TruncateString(&text, B_TRUNCATE_END,
			frame.Width() - 2 * be_plain_font->Size());
		owner->DrawString(text, BPoint(frame.left + be_plain_font->Size(),
			floorf((frame.top + frame.bottom + height.ascent
				- height.descent) / 2)));
		owner->SetHighUIColor(B_LIST_ITEM_TEXT_COLOR, B_LIGHTEN_1_TINT);
		owner->StrokeLine(frame.LeftBottom(), frame.RightBottom());
		owner->PopState();
	}

private:
	BFont fFont;
};


/*!	The colour being chosen, large, with its name. */
class ColorWell : public BView {
public:
	ColorWell(color_which which, const char* label)
		:
		BView("color well", B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE),
		fWhich(which),
		fLabel(label)
	{
		SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		float height = TargetSize() * 2;
		SetExplicitMinSize(BSize(B_SIZE_UNSET, height));
		SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, height));
	}

	virtual void Draw(BRect update)
	{
		BRect bounds = Bounds();
		float inset = be_plain_font->Size();
		BRect well = bounds.InsetByCopy(inset, inset * 0.75f);
		rgb_color color = ui_color(fWhich);
		SetHighColor(color);
		FillRoundRect(well, inset * 0.6f, inset * 0.6f);
		SetHighColor(tint_color(color, color.IsDark() ? 0.5f : 1.3f));
		StrokeRoundRect(well, inset * 0.6f, inset * 0.6f);

		BFont font(be_bold_font);
		font.SetSize(be_plain_font->Size() * 1.15f);
		SetFont(&font);
		font_height height;
		font.GetHeight(&height);
		SetHighColor(color.IsDark() ? make_color(255, 255, 255)
			: make_color(0, 0, 0));
		SetLowColor(color);
		BString text(fLabel);
		char hex[16];
		snprintf(hex, sizeof(hex), "  #%02X%02X%02X", color.red, color.green,
			color.blue);
		text << hex;
		DrawString(text, BPoint(well.left + inset, floorf((well.top
			+ well.bottom + height.ascent - height.descent) / 2)));
	}

private:
	color_which fWhich;
	BString fLabel;
};


/*!	A palette of colours as large squares to tap: a row of greys, then the
	hues in four shades each. A tap sends `message` with "color".
*/
class ColorPalette : public BView {
public:
	ColorPalette(BMessage* message)
		:
		BView("palette", B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE
			| B_FRAME_EVENTS),
		fMessage(message),
		fPressed(-1)
	{
		SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		static const float kGreys[] = {
			1.0f, 0.95f, 0.9f, 0.82f, 0.72f, 0.6f, 0.5f, 0.4f, 0.3f, 0.2f,
			0.1f, 0.0f
		};
		for (float grey : kGreys) {
			uint8 value = (uint8)(grey * 255);
			fColors.push_back(make_color(value, value, value));
		}
		static const float kHues[] = {
			0, 25, 45, 60, 100, 145, 175, 200, 220, 250, 280, 320
		};
		static const float kShades[][2] = {
			{ 0.85f, 0.75f }, { 0.65f, 0.6f }, { 0.5f, 0.45f },
			{ 0.35f, 0.3f }
		};
		for (const float* shade : kShades) {
			for (float hue : kHues)
				fColors.push_back(_FromHSL(hue, shade[1], shade[0]));
		}
	}

	virtual ~ColorPalette()
	{
		delete fMessage;
	}

	virtual bool HasHeightForWidth() { return true; }

	virtual void GetHeightForWidth(float width, float* min, float* max,
		float* preferred)
	{
		float height = _Rows(width) * _Cell(width) + _Inset() * 2;
		if (min != NULL)
			*min = height;
		if (max != NULL)
			*max = height;
		if (preferred != NULL)
			*preferred = height;
	}

	virtual BSize MinSize()
	{
		return BSize(TargetSize() * 4, TargetSize() * 2);
	}

	virtual void Draw(BRect update)
	{
		float cell = _Cell(Bounds().Width());
		for (size_t i = 0; i < fColors.size(); i++) {
			BRect frame = _Frame(i, cell).InsetByCopy(3, 3);
			if (!frame.Intersects(update))
				continue;
			rgb_color color = fColors[i];
			SetHighColor(color);
			FillRoundRect(frame, 5, 5);
			SetHighColor(tint_color(color, color.IsDark() ? 0.6f : 1.25f));
			StrokeRoundRect(frame, 5, 5);
			if ((int32)i == fPressed) {
				SetHighUIColor(B_CONTROL_HIGHLIGHT_COLOR);
				SetPenSize(3);
				StrokeRoundRect(frame.InsetByCopy(-2, -2), 6, 6);
				SetPenSize(1);
			}
		}
	}

	virtual void MouseDown(BPoint where)
	{
		fPressed = _IndexAt(where);
		Invalidate();
		SetMouseEventMask(B_POINTER_EVENTS, B_NO_POINTER_HISTORY);
	}

	virtual void MouseUp(BPoint where)
	{
		int32 index = _IndexAt(where);
		int32 pressed = fPressed;
		fPressed = -1;
		Invalidate();
		if (index < 0 || index != pressed)
			return;
		BMessage message(*fMessage);
		message.AddData("color", B_RGB_COLOR_TYPE, &fColors[index],
			sizeof(rgb_color));
		Window()->PostMessage(&message);
	}

private:
	float _Inset() const { return be_plain_font->Size(); }

	// a row for each shade where there is the room, else half a row
	int32 _Columns(float width) const
	{
		int32 columns = (int32)((width - 2 * _Inset()) / (TargetSize() * 1.2f));
		return columns >= 12 ? 12 : columns >= 6 ? 6 : 4;
	}

	int32 _Rows(float width) const
	{
		int32 columns = _Columns(width);
		return (fColors.size() + columns - 1) / columns;
	}

	float _Cell(float width) const
	{
		return floorf((width - 2 * _Inset()) / _Columns(width));
	}

	BRect _Frame(int32 index, float cell) const
	{
		int32 columns = _Columns(Bounds().Width());
		BRect frame(0, 0, cell - 1, cell - 1);
		frame.OffsetTo(_Inset() + (index % columns) * cell,
			_Inset() + (index / columns) * cell);
		return frame;
	}

	int32 _IndexAt(BPoint where) const
	{
		float cell = _Cell(Bounds().Width());
		for (size_t i = 0; i < fColors.size(); i++) {
			if (_Frame(i, cell).Contains(where))
				return i;
		}
		return -1;
	}

	static rgb_color _FromHSL(float hue, float saturation, float lightness)
	{
		float c = (1 - fabsf(2 * lightness - 1)) * saturation;
		float h = hue / 60;
		float x = c * (1 - fabsf(fmodf(h, 2) - 1));
		float r = 0, g = 0, b = 0;
		if (h < 1) { r = c; g = x; }
		else if (h < 2) { r = x; g = c; }
		else if (h < 3) { g = c; b = x; }
		else if (h < 4) { g = x; b = c; }
		else if (h < 5) { r = x; b = c; }
		else { r = c; b = x; }
		float m = lightness - c / 2;
		return make_color((uint8)((r + m) * 255), (uint8)((g + m) * 255),
			(uint8)((b + m) * 255));
	}

	std::vector<rgb_color> fColors;
	BMessage* fMessage;
	int32 fPressed;
};


}	// namespace


static BMessage*
open_message(const char* page, const char* title)
{
	BMessage* message = new BMessage(kMobileOpen);
	message->AddString("page", page);
	message->AddString("title", title);
	return message;
}


void
AppearanceWindow::_BuildMobile()
{
	fMobile = new Navigator("mobile", true);
	fMobile->SetRoot(_NewPage("root"));
	fMobile->SetDefaultDetail([this]() {
		Page* page = _NewPage("fonts");
		_BuildPage(page);
		return page;
	});
	fMobile->Hide();
}


void
AppearanceWindow::_SetMobileView(bool mobile)
{
	if (!fPresentation.Set(this, fDesktop, fMobile, mobile))
		return;
	if (mobile) {
		fMobile->PopToRoot();
		_RefreshMobile();
	}
}


void
AppearanceWindow::_RefreshMobile()
{
	if (!fPresentation.IsMobile())
		return;
	fMobile->ForEachPage([this](Page* page) { _BuildPage(page); });
}


/*!	A page for `id`: "root", "fonts", "font:<name>", "size:<name>",
	"family:<name>:<index>", "colors", "color:<which>", "look" or
	"antialiasing".
*/
Page*
AppearanceWindow::_NewPage(const char* id)
{
	BString name(id);
	BString title;
	if (name == "root")
		title = B_TRANSLATE_SYSTEM_NAME("Appearance");
	else if (name == "fonts")
		title = B_TRANSLATE("Fonts");
	else if (name == "colors")
		title = B_TRANSLATE("Colors");
	else if (name == "look")
		title = B_TRANSLATE("Look and feel");
	else if (name == "antialiasing")
		title = B_TRANSLATE("Antialiasing");
	else if (name.StartsWith("size:"))
		title = B_TRANSLATE("Size");

	for (const auto& font : kFonts) {
		if (name == (BString("font:") << font.name))
			title = B_TRANSLATE_NOCOLLECT(font.label);
	}

	if (name.StartsWith("family:")) {
		BString fontName;
		name.CopyInto(fontName, 7, name.FindLast(':') - 7);
		int32 index = atoi(name.String() + name.FindLast(':') + 1);
		if (FontSelectionView* view = fFontSettings->SelectionView(fontName)) {
			if (BMenuItem* item = view->FontsMenu()->ItemAt(index))
				title = item->Label();
		}
	}

	if (name.StartsWith("color:")) {
		color_which which = (color_which)atoi(name.String() + 6);
		for (int32 i = 0; i < fColorsView->CountColors(); i++) {
			if (fColorsView->ColorWhichAt(i) == which)
				title = fColorsView->ColorLabelAt(i);
		}
		BGroupView* content = new BGroupView(B_VERTICAL, 0);
		content->SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		BMessage* message = new BMessage(kMobileColor);
		message->AddInt32("which", which);
		BLayoutBuilder::Group<>(content)
			.Add(new ColorWell(which, title))
			.Add(new ColorPalette(message))
			.AddGlue();
		return new Page(id, title, content);
	}

	return new Page(id, title);
}


void
AppearanceWindow::_BuildPage(Page* page)
{
	BString id(page->Id());
	TableView* table = page->Table();
	if (table == NULL) {
		// a colour page: its well shows the colour as it is now
		page->Invalidate();
		if (BView* well = page->FindView("color well"))
			well->Invalidate();
		return;
	}
	table->RemoveRows();

	if (id == "root") {
		AddRow(table, B_TRANSLATE("Fonts"),
			font_description(fFontSettings->SelectionView("plain")
				->CurrentFont()),
			open_message("fonts", B_TRANSLATE("Fonts")))
			->SetGlyph(BMobileKit::B_GLYPH_BOOK);
		BBitmap* swatch = swatch_bitmap(ui_color(B_PANEL_BACKGROUND_COLOR));
		AddRow(table, B_TRANSLATE("Colors"), NULL,
			open_message("colors", B_TRANSLATE("Colors")))->SetIcon(swatch);
		delete swatch;
		BMenuItem* decor = fLookAndFeelSettings->DecorMenu()->FindMarked();
		AddRow(table, B_TRANSLATE("Look and feel"),
			decor != NULL ? decor->Label() : NULL,
			open_message("look", B_TRANSLATE("Look and feel")))
			->SetGlyph(BMobileKit::B_GLYPH_PAGES);
		BMenuItem* antialiasing
			= fAntialiasingSettings->AntialiasingMenu()->FindMarked();
		AddRow(table, B_TRANSLATE("Antialiasing"),
			antialiasing != NULL ? antialiasing->Label() : NULL,
			open_message("antialiasing", B_TRANSLATE("Antialiasing")))
			->SetGlyph(BMobileKit::B_GLYPH_GLASSES);

		if (_IsRevertable() || _IsDefaultable()) {
			AddHeader(table, B_TRANSLATE("Reset"));
			if (_IsRevertable()) {
				AddRow(table, B_TRANSLATE("Revert"),
					B_TRANSLATE("Back to the settings from when this opened"),
					new BMessage(kMsgRevert), B_ROW_NO_ACCESSORY);
			}
			if (_IsDefaultable()) {
				AddRow(table, B_TRANSLATE("Defaults"), NULL,
					new BMessage(kMsgSetDefaults), B_ROW_NO_ACCESSORY);
			}
		}
		return;
	}

	if (id == "fonts") {
		for (const auto& font : kFonts) {
			FontSelectionView* view = fFontSettings->SelectionView(font.name);
			BString page("font:");
			page << font.name;
			AddRow(table, B_TRANSLATE_NOCOLLECT(font.label),
				font_description(view->CurrentFont()),
				open_message(page, B_TRANSLATE_NOCOLLECT(font.label)));
		}
		return;
	}

	if (id.StartsWith("font:") || id.StartsWith("size:")) {
		BString name = id.String() + 5;
		FontSelectionView* view = fFontSettings->SelectionView(name);
		if (view == NULL)
			return;
		const BFont& font = view->CurrentFont();

		if (id.StartsWith("size:")) {
			AddHeader(table, B_TRANSLATE("Size"));
			for (int32 size : kFontSizes) {
				BMessage* message = new BMessage(kMobileSize);
				message->AddString("font", name);
				message->AddInt32("size", size);
				BString label;
				label.SetToFormat(B_TRANSLATE("%d pt"), (int)size);
				AddChoice(table, label, (int32)font.Size() == size, message);
			}
			return;
		}

		table->AddItem(new FontSampleRow(font));
		BString size;
		size.SetToFormat(B_TRANSLATE("%d pt"), (int)font.Size());
		AddRow(table, B_TRANSLATE("Size"), size,
			open_message(BString("size:") << name, B_TRANSLATE("Size")));
		AddHeader(table, B_TRANSLATE("Family"));
		font_style style;
		font.GetFamilyAndStyle(NULL, &style);
		BMenu* families = view->FontsMenu();
		for (int32 i = 0; i < families->CountItems(); i++) {
			BMenuItem* family = families->ItemAt(i);
			BString page;
			page.SetToFormat("family:%s:%" B_PRId32, name.String(), i);
			TableRow* row = AddRow(table, family->Label(),
				family->IsMarked() ? (const char*)style : NULL,
				open_message(page, family->Label()));
			if (family->IsMarked())
				row->SetGlyph(BMobileKit::B_GLYPH_CHECK);
		}
		return;
	}

	if (id.StartsWith("family:")) {
		BString name;
		id.CopyInto(name, 7, id.FindLast(':') - 7);
		int32 index = atoi(id.String() + id.FindLast(':') + 1);
		FontSelectionView* view = fFontSettings->SelectionView(name);
		BMenuItem* family = view != NULL
			? view->FontsMenu()->ItemAt(index) : NULL;
		if (family == NULL || family->Submenu() == NULL)
			return;
		AddHeader(table, B_TRANSLATE("Style"));
		AddMenuChoices(table, family->Submenu(), kMobileMenu);
		// a style chosen, back to the font
		for (int32 i = 0; i < table->CountItems(); i++) {
			TableRow* row = table->RowAt(i);
			if (row != NULL && row->Message() != NULL)
				row->Message()->AddBool("back", true);
		}
		return;
	}

	if (id == "colors") {
		AddSwitch(table, B_TRANSLATE("Automatically pick secondary colors"),
			NULL, fColorsView->AutoSelect(), new BMessage(kMobileAutoColors));
		AddHeader(table, B_TRANSLATE("Colors"));
		for (int32 i = 0; i < fColorsView->CountColors(); i++) {
			color_which which = fColorsView->ColorWhichAt(i);
			BString page;
			page.SetToFormat("color:%d", (int)which);
			TableRow* row = AddRow(table, fColorsView->ColorLabelAt(i), NULL,
				open_message(page, fColorsView->ColorLabelAt(i)));
			BBitmap* swatch = swatch_bitmap(ui_color(which));
			row->SetIcon(swatch);
			delete swatch;
		}
		return;
	}

	if (id == "look") {
		AddHeader(table, B_TRANSLATE("Window decorator"));
		AddMenuChoices(table, fLookAndFeelSettings->DecorMenu(), kMobileMenu);
		AddHeader(table, B_TRANSLATE("Control look"));
		AddMenuChoices(table, fLookAndFeelSettings->ControlLookMenu(),
			kMobileMenu);
		AddHeader(table, B_TRANSLATE("Scroll bar arrows"));
		bool doubleArrows = fLookAndFeelSettings->DoubleScrollBarArrows();
		for (int32 i = 0; i < 2; i++) {
			BMessage* message = new BMessage(kMobileArrows);
			message->AddBool("double", i == 1);
			AddChoice(table, i == 0 ? B_TRANSLATE("Single")
				: B_TRANSLATE("Double"), doubleArrows == (i == 1), message);
		}
		return;
	}

	if (id == "antialiasing") {
		AddHeader(table, B_TRANSLATE("Antialiasing type"));
		AddMenuChoices(table, fAntialiasingSettings->AntialiasingMenu(),
			kMobileMenu);
		AddHeader(table, B_TRANSLATE("Glyph hinting"));
		AddMenuChoices(table, fAntialiasingSettings->HintingMenu(),
			kMobileMenu);
		if (fAntialiasingSettings->SubpixelAntialiasing()) {
			AddHeader(table, B_TRANSLATE("Reduce colored edges"));
			int32 current = fAntialiasingSettings->AverageWeight();
			// the nearest step is the chosen one
			int32 nearest = 0;
			for (int32 i = 0; i < (int32)B_COUNT_OF(kAverageWeights); i++) {
				if (abs(kAverageWeights[i] - current)
						< abs(kAverageWeights[nearest] - current)) {
					nearest = i;
				}
			}
			for (int32 i = 0; i < (int32)B_COUNT_OF(kAverageWeights); i++) {
				int32 value = kAverageWeights[i];
				BString label;
				if (value == 0)
					label = B_TRANSLATE("Off");
				else if (value == 255)
					label = B_TRANSLATE("Strong");
				else
					label.SetToFormat("%d", (int)value);
				BMessage* message = new BMessage(kMobileWeight);
				message->AddInt32("value", value);
				AddChoice(table, label, i == nearest, message);
			}
		}
		return;
	}
}


bool
AppearanceWindow::_MobileMessage(BMessage* message)
{
	switch (message->what) {
		case BMobileKit::B_MOBILE_VIEW_CHANGED:
			_SetMobileView(message->GetBool("mobile", false));
			return true;

		case kMobileOpen:
		{
			// opened from the page whose table sent it
			Page* from = NULL;
			BView* source = NULL;
			if (message->FindPointer("source", (void**)&source) == B_OK) {
				fMobile->ForEachPage([&](Page* page) {
					if (page->Table() == source)
						from = page;
				});
			}
			Page* page = _NewPage(message->GetString("page", ""));
			fMobile->Push(page, from);
			_BuildPage(page);
			return true;
		}

		case kMobileMenu:
			InvokeMenuChoice(message);
			if (message->GetBool("back", false))
				fMobile->Back(fMobile->TopPage());
			return true;

		case kMobileSize:
		{
			FontSelectionView* view = fFontSettings->SelectionView(
				message->GetString("font", ""));
			if (view != NULL)
				view->SetFontSize(message->GetInt32("size", 12));
			fMobile->Back(fMobile->TopPage());
			PostMessage(kMsgUpdate);
			return true;
		}

		case kMobileAutoColors:
			fColorsView->SetAutoSelect(!fColorsView->AutoSelect());
			_RefreshMobile();
			return true;

		case kMobileColor:
		{
			const rgb_color* color;
			ssize_t size;
			if (message->FindData("color", B_RGB_COLOR_TYPE,
					(const void**)&color, &size) == B_OK) {
				fColorsView->SetColor(
					(color_which)message->GetInt32("which", 0), *color);
			}
			return true;
		}

		case kMobileArrows:
			fLookAndFeelSettings->SetDoubleScrollBarArrows(
				message->GetBool("double", false));
			return true;

		case kMobileWeight:
			fAntialiasingSettings->SetAverageWeight(
				message->GetInt32("value", 120));
			return true;
	}
	return false;
}
