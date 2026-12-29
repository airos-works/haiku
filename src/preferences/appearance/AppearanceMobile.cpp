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


using namespace BMobileKit::Settings;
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
	fMobile = new ListNavigator("mobile", true);
	fMobile->SetRoot(_NewPage("root"));
	fMobile->SetDefaultDetail([this]() {
		ListPage* page = _NewPage("fonts");
		_BuildPage(page);
		return page;
	});
	fMobile->Hide();
}


void
AppearanceWindow::_SetMobileView(bool mobile)
{
	if (!fPresentation.Set(this, fMobile, mobile))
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
	fMobile->ForEachPage([this](ListPage* page) { _BuildPage(page); });
}


/*!	A page for `id`: "root", "fonts", "font:<name>", "size:<name>",
	"family:<name>:<index>", "colors", "color:<which>", "look" or
	"antialiasing".
*/
ListPage*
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
		return new ListPage(id, title, content);
	}

	return new ListPage(id, title);
}


void
AppearanceWindow::_BuildPage(ListPage* page)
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
		AddLinkRow(table, B_TRANSLATE("Fonts"),
			font_description(fFontSettings->SelectionView("plain")
				->CurrentFont()),
			open_message("fonts", B_TRANSLATE("Fonts")))
			->SetGlyph(BMobileKit::B_GLYPH_BOOK);
		BBitmap* swatch = SwatchBitmap(ui_color(B_PANEL_BACKGROUND_COLOR));
		AddLinkRow(table, B_TRANSLATE("Colors"), NULL,
			open_message("colors", B_TRANSLATE("Colors")))->SetIcon(swatch);
		delete swatch;
		BMenuItem* theme = fLookAndFeelSettings->ThemeMenu()->FindMarked();
		AddLinkRow(table, B_TRANSLATE("Look and feel"),
			theme != NULL ? theme->Label() : NULL,
			open_message("look", B_TRANSLATE("Look and feel")))
			->SetGlyph(BMobileKit::B_GLYPH_PAGES);
		BMenuItem* antialiasing
			= fAntialiasingSettings->AntialiasingMenu()->FindMarked();
		AddLinkRow(table, B_TRANSLATE("Antialiasing"),
			antialiasing != NULL ? antialiasing->Label() : NULL,
			open_message("antialiasing", B_TRANSLATE("Antialiasing")))
			->SetGlyph(BMobileKit::B_GLYPH_GLASSES);

		if (_IsRevertable() || _IsDefaultable()) {
			AddHeader(table, B_TRANSLATE("Reset"));
			if (_IsRevertable()) {
				AddLinkRow(table, B_TRANSLATE("Revert"),
					B_TRANSLATE("Back to the settings from when this opened"),
					new BMessage(kMsgRevert), B_ROW_NO_ACCESSORY);
			}
			if (_IsDefaultable()) {
				AddLinkRow(table, B_TRANSLATE("Defaults"), NULL,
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
			AddLinkRow(table, B_TRANSLATE_NOCOLLECT(font.label),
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
		AddLinkRow(table, B_TRANSLATE("Size"), size,
			open_message(BString("size:") << name, B_TRANSLATE("Size")));
		AddHeader(table, B_TRANSLATE("Family"));
		font_style style;
		font.GetFamilyAndStyle(NULL, &style);
		BMenu* families = view->FontsMenu();
		for (int32 i = 0; i < families->CountItems(); i++) {
			BMenuItem* family = families->ItemAt(i);
			BString page;
			page.SetToFormat("family:%s:%" B_PRId32, name.String(), i);
			TableRow* row = AddLinkRow(table, family->Label(),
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
			TableRow* row = AddLinkRow(table, fColorsView->ColorLabelAt(i), NULL,
				open_message(page, fColorsView->ColorLabelAt(i)));
			BBitmap* swatch = SwatchBitmap(ui_color(which));
			row->SetIcon(swatch);
			delete swatch;
		}
		return;
	}

	if (id == "look") {
		AddHeader(table, B_TRANSLATE("Theme"));
		AddMenuChoices(table, fLookAndFeelSettings->ThemeMenu(), kMobileMenu);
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
			ListPage* from = NULL;
			BView* source = NULL;
			if (message->FindPointer("source", (void**)&source) == B_OK) {
				fMobile->ForEachPage([&](ListPage* page) {
					if (page->Table() == source)
						from = page;
				});
			}
			ListPage* page = _NewPage(message->GetString("page", ""));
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
