/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "Inspector.h"

#include <math.h>
#include <stdio.h>

#include <Accessible.h>
#include <Button.h>
#include <CardLayout.h>
#include <Catalog.h>
#include <DateTimeFormat.h>
#include <LayoutBuilder.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <NumberFormat.h>
#include <PopUpMenu.h>
#include <SeparatorView.h>
#include <StringForSize.h>
#include <StringView.h>
#include <TextView.h>
#include <Window.h>

#include "Constants.h"
#include "ImageLoader.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Inspector"


const char*
effect_name(effect_type type)
{
	switch (type) {
		case kEffectNone:
			return B_TRANSLATE("None");
		case kEffectBlur:
			return B_TRANSLATE("Blur");
		case kEffectSharpen:
			return B_TRANSLATE("Sharpen");
		case kEffectPixelate:
			return B_TRANSLATE("Pixelate");
		case kEffectBulge:
			return B_TRANSLATE("Bulge");
		case kEffectSwirl:
			return B_TRANSLATE("Swirl");
		case kEffectRipple:
			return B_TRANSLATE("Ripple");
		case kEffectWave:
			return B_TRANSLATE("Wave");
		case kEffectLens:
			return B_TRANSLATE("Lens");
		case kEffectPerspective:
			return B_TRANSLATE("Perspective");
		case kEffectPush:
			return B_TRANSLATE("Push");
	}
	return "";
}


static const char*
effect_hint(effect_type type)
{
	switch (type) {
		case kEffectNone:
			return B_TRANSLATE("Choose an effect to see it on the image.");
		case kEffectBlur:
		case kEffectSharpen:
		case kEffectPixelate:
			return B_TRANSLATE("Works on the selection, or on the whole "
				"image if nothing is selected.");
		case kEffectBulge:
		case kEffectSwirl:
		case kEffectRipple:
			return B_TRANSLATE("Click on the image to place the center, or "
				"drag it.");
		case kEffectPerspective:
			return B_TRANSLATE("Drag the corners of the image.");
		case kEffectPush:
			return B_TRANSLATE("Drag over the image to push parts of it.");
		default:
			return "";
	}
}


// #pragma mark - PercentSlider


// A slider with its value beside it. A double click sets it back.
class PercentSlider : public BSlider {
public:
	PercentSlider(const char* name, const char* label, uint32 command,
		uint32 doneCommand, int32 minimum, int32 maximum)
		:
		BSlider(name, NULL, new BMessage(doneCommand), minimum, maximum,
			B_HORIZONTAL),
		fNeutral(0),
		fLabel(new BStringView(NULL, label)),
		fValue(new BStringView(NULL, "0"))
	{
		SetModificationMessage(new BMessage(command));
		SetBarThickness(4);
		SetKeyIncrementValue(5);
		BAccessible::SetName(this, label);
		fValue->SetAlignment(B_ALIGN_RIGHT);
		// as wide as the longest value, so that nothing moves
		fValue->SetExplicitMinSize(BSize(fValue->StringWidth("−100"),
			B_SIZE_UNSET));
		SetExplicitMinSize(BSize(be_plain_font->StringWidth("m") * 9,
			B_SIZE_UNSET));
	}

	BStringView* LabelView() const { return fLabel; }
	BStringView* ValueView() const { return fValue; }

	virtual void SetValue(int32 value)
	{
		BSlider::SetValue(value);
		_Update();
	}

	virtual void SetEnabled(bool enabled)
	{
		BSlider::SetEnabled(enabled);
		rgb_color color = ui_color(B_PANEL_TEXT_COLOR);
		if (!enabled)
			color = mix_color(color, ui_color(B_PANEL_BACKGROUND_COLOR), 128);
		if (fLabel->HighColor() == color)
			return;
		fLabel->SetHighColor(color);
		fValue->SetHighColor(color);
		fLabel->Invalidate();
		fValue->Invalidate();
	}

	virtual void MouseDown(BPoint where)
	{
		BMessage* message = Window()->CurrentMessage();
		if (IsEnabled() && message != NULL
			&& message->GetInt32("clicks", 1) == 2) {
			SetValue(fNeutral);
			Invoke();
			return;
		}
		BSlider::MouseDown(where);
	}

	void SetNeutral(int32 value) { fNeutral = value; }

	void SetVisible(bool visible)
	{
		BView* views[] = { this, fLabel, fValue };
		for (BView* view : views) {
			if (visible && view->IsHidden(view))
				view->Show();
			else if (!visible && !view->IsHidden(view))
				view->Hide();
		}
	}

private:
	void _Update()
	{
		BString text;
		int32 value = Value();
		if (value < 0)
			text.SetToFormat("−%d", (int)-value);
		else
			text.SetToFormat("%d", (int)value);
		fValue->SetText(text.String());
	}

	int32			fNeutral;
	BStringView*	fLabel;
	BStringView*	fValue;
};


// #pragma mark - Inspector


Inspector::Inspector()
	:
	BGroupView("inspector", B_VERTICAL, 0),
	fPage(kPageNone)
{
	SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	SetLowUIColor(B_PANEL_BACKGROUND_COLOR);

	fTitle = new BStringView("title", "");
	BFont font(be_bold_font);
	fTitle->SetFont(&font);
	fTitle->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));

	BView* cards = new BView("pages", 0);
	fCards = new BCardLayout();
	cards->SetLayout(fCards);
	cards->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	fCards->AddView(_BuildAdjustPage());
	fCards->AddView(_BuildEffectsPage());
	fCards->AddView(_BuildCropPage());
	fCards->AddView(_BuildInfoPage());

	BLayoutBuilder::Group<>(this)
		.SetInsets(B_USE_ITEM_INSETS, B_USE_ITEM_INSETS, B_USE_ITEM_INSETS,
			B_USE_ITEM_INSETS)
		.Add(fTitle)
		.AddStrut(B_USE_SMALL_SPACING)
		.Add(cards);

	float width = ceilf(be_plain_font->StringWidth("m") * 25);
	SetExplicitMinSize(BSize(width, B_SIZE_UNSET));
	SetExplicitMaxSize(BSize(width, B_SIZE_UNLIMITED));
}


void
Inspector::AttachedToWindow()
{
	BGroupView::AttachedToWindow();
	// everything here is for the window
	for (PercentSlider* slider : fSliders)
		slider->SetTarget(Window());
	fStrength->SetTarget(Window());
	fSize->SetTarget(Window());
	fReset->SetTarget(Window());
	fApplyEffect->SetTarget(Window());
	fCancelEffect->SetTarget(Window());
	fEffectField->Menu()->SetTargetForItems(Window());
	fAspectField->Menu()->SetTargetForItems(Window());
}


void
Inspector::UpdateColors()
{
	rgb_color color = ui_color(B_PANEL_TEXT_COLOR);
	fHint->SetFontAndColor(0, fHint->TextLength(), be_plain_font, B_FONT_ALL,
		&color);
}


void
Inspector::ShowPage(inspector_page page)
{
	fPage = page;
	if (page == kPageNone)
		return;
	const char* titles[] = { B_TRANSLATE("Adjust"), B_TRANSLATE("Effects"),
		B_TRANSLATE("Crop"), B_TRANSLATE("Information") };
	fTitle->SetText(titles[page]);
	fCards->SetVisibleItem(page);
}


BView*
Inspector::_BuildAdjustPage()
{
	struct {
		const char*	name;
		const char*	label;
		int32		minimum;
	} const kSliders[] = {
		{ "exposure", B_TRANSLATE("Exposure"), -100 },
		{ "contrast", B_TRANSLATE("Contrast"), -100 },
		{ "highlights", B_TRANSLATE("Highlights"), -100 },
		{ "shadows", B_TRANSLATE("Shadows"), -100 },
		{ "whites", B_TRANSLATE("Whites"), -100 },
		{ "blacks", B_TRANSLATE("Blacks"), -100 },
		{ "saturation", B_TRANSLATE("Saturation"), -100 },
		{ "warmth", B_TRANSLATE("Warmth"), -100 },
		{ "tint", B_TRANSLATE("Tint"), -100 },
		{ "sharpness", B_TRANSLATE("Sharpness"), 0 }
	};

	BView* page = new BView("adjust", 0);
	page->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	BGridView* table = new BGridView(B_USE_SMALL_SPACING, 0);
	BGridLayout* grid = table->GridLayout();
	int32 row = 0;
	for (const auto& entry : kSliders) {
		PercentSlider* slider = new PercentSlider(entry.name, entry.label,
			kMsgAdjustmentsChanged, kMsgAdjustmentsDone, entry.minimum, 100);
		fSliders.push_back(slider);
		if (row == 6 || row == 10) {
			// between light and color, and before detail
			grid->AddItem(BSpaceLayoutItem::CreateVerticalStrut(
				B_USE_SMALL_SPACING), 0, row++);
		}
		grid->AddView(slider->LabelView(), 0, row);
		grid->AddView(slider, 1, row);
		grid->AddView(slider->ValueView(), 2, row);
		row++;
	}
	grid->SetColumnWeight(1, 10);

	BButton* enhance = new BButton("enhance", B_TRANSLATE("Auto enhance"),
		new BMessage(kMsgAutoEnhance));
	fReset = new BButton("reset", B_TRANSLATE("Reset"),
		new BMessage(kMsgResetAdjustments));

	BLayoutBuilder::Group<>(page, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.Add(table)
		.AddGroup(B_HORIZONTAL)
			.Add(fReset)
			.AddGlue()
			.Add(enhance)
		.End()
		.AddGlue();
	return page;
}


BView*
Inspector::_BuildEffectsPage()
{
	BPopUpMenu* menu = new BPopUpMenu("effect");
	for (int32 i = kEffectNone; i <= kEffectPush; i++) {
		if (i == kEffectBlur || i == kEffectBulge)
			menu->AddSeparatorItem();
		BMessage* message = new BMessage(kMsgChooseEffect);
		message->AddInt32("effect", i);
		menu->AddItem(new BMenuItem(effect_name((effect_type)i), message));
	}
	menu->ItemAt(0)->SetMarked(true);
	fEffectField = new BMenuField("effect", B_TRANSLATE("Effect:"), menu);

	fStrength = new PercentSlider("strength", B_TRANSLATE("Strength"),
		kMsgEffectChanged, kMsgEffectChanged, 0, 100);
	fStrength->SetNeutral(50);
	fSize = new PercentSlider("size", B_TRANSLATE("Size"), kMsgEffectChanged,
		kMsgEffectChanged, 0, 100);
	fSize->SetNeutral(50);

	fHint = new BTextView("hint");
	fHint->MakeEditable(false);
	fHint->MakeSelectable(false);
	fHint->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	fHint->SetLowUIColor(B_PANEL_BACKGROUND_COLOR);
	rgb_color color = ui_color(B_PANEL_TEXT_COLOR);
	fHint->SetFontAndColor(be_plain_font, B_FONT_ALL, &color);
	fHint->SetExplicitMinSize(BSize(B_SIZE_UNSET,
		ceilf(be_plain_font->Size() * 4.5)));
	fHint->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED,
		ceilf(be_plain_font->Size() * 4.5)));

	fCancelEffect = new BButton("cancel", B_TRANSLATE("Cancel"),
		new BMessage(kMsgCancelEffect));
	fApplyEffect = new BButton("apply", B_TRANSLATE("Apply"),
		new BMessage(kMsgApplyEffect));

	BView* page = new BView("effects", 0);
	page->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	BLayoutBuilder::Group<>(page, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.Add(fEffectField)
		.AddGrid(B_USE_SMALL_SPACING, B_USE_SMALL_SPACING)
			.Add(fStrength->LabelView(), 0, 0)
			.Add(fStrength, 1, 0)
			.Add(fStrength->ValueView(), 2, 0)
			.Add(fSize->LabelView(), 0, 1)
			.Add(fSize, 1, 1)
			.Add(fSize->ValueView(), 2, 1)
			.SetColumnWeight(1, 10)
		.End()
		.Add(fHint)
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(fCancelEffect)
			.Add(fApplyEffect)
		.End()
		.AddGlue();
	return page;
}


BView*
Inspector::_BuildCropPage()
{
	struct {
		const char*	label;
		int32		width;
		int32		height;
	} const kAspects[] = {
		{ B_TRANSLATE("Any"), 0, 0 },
		{ B_TRANSLATE("As the image"), -1, -1 },
		{ NULL, 0, 0 },
		{ B_TRANSLATE("Square"), 1, 1 },
		{ "3 : 2", 3, 2 },
		{ "4 : 3", 4, 3 },
		{ "5 : 4", 5, 4 },
		{ "16 : 9", 16, 9 },
		{ NULL, 0, 0 },
		{ "2 : 3", 2, 3 },
		{ "3 : 4", 3, 4 },
		{ "4 : 5", 4, 5 },
		{ "9 : 16", 9, 16 }
	};
	BPopUpMenu* menu = new BPopUpMenu("aspect");
	for (const auto& aspect : kAspects) {
		if (aspect.label == NULL) {
			menu->AddSeparatorItem();
			continue;
		}
		BMessage* message = new BMessage(kMsgSetCropAspect);
		message->AddInt32("width", aspect.width);
		message->AddInt32("height", aspect.height);
		menu->AddItem(new BMenuItem(aspect.label, message));
	}
	menu->ItemAt(0)->SetMarked(true);
	fAspectField = new BMenuField("aspect", B_TRANSLATE("Shape:"), menu);

	fCropSize = new BStringView("size", "");
	fCropSize->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));

	BButton* cancel = new BButton("cancel", B_TRANSLATE("Cancel"),
		new BMessage(kMsgCancelCrop));
	fApplyCrop = new BButton("crop", B_TRANSLATE("Crop"),
		new BMessage(kMsgApplyCrop));

	BView* page = new BView("crop", 0);
	page->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	BLayoutBuilder::Group<>(page, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.Add(fAspectField)
		.AddGroup(B_HORIZONTAL)
			.Add(new BStringView(NULL, B_TRANSLATE("Size:")))
			.Add(fCropSize)
		.End()
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(cancel)
			.Add(fApplyCrop)
		.End()
		.AddGlue();
	return page;
}


enum {
	kInfoName = 0,
	kInfoKind,
	kInfoDimensions,
	kInfoSize,
	kInfoModified,
	kInfoCamera,
	kInfoLens,
	kInfoTaken,
	kInfoExposure,
	kInfoSensitivity,
	kInfoFocalLength,
	kInfoLineCount
};


BView*
Inspector::_BuildInfoPage()
{
	const char* const kLabels[kInfoLineCount] = {
		B_TRANSLATE("Name:"),
		B_TRANSLATE("Kind:"),
		B_TRANSLATE("Dimensions:"),
		B_TRANSLATE("Size:"),
		B_TRANSLATE("Modified:"),
		B_TRANSLATE("Camera:"),
		B_TRANSLATE("Lens:"),
		B_TRANSLATE("Taken:"),
		B_TRANSLATE("Exposure:"),
		B_TRANSLATE("Sensitivity:"),
		B_TRANSLATE("Focal length:")
	};

	BView* page = new BView("information", 0);
	page->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	BGridView* table = new BGridView(B_USE_SMALL_SPACING, B_USE_SMALL_SPACING);
	BGridLayout* grid = table->GridLayout();
	for (int32 i = 0; i < kInfoLineCount; i++) {
		BStringView* label = new BStringView(NULL, kLabels[i]);
		label->SetAlignment(B_ALIGN_RIGHT);
		BStringView* value = new BStringView(NULL, "");
		value->SetTruncation(i == kInfoName ? B_TRUNCATE_MIDDLE
			: B_TRUNCATE_END);
		value->SetExplicitMinSize(BSize(20, B_SIZE_UNSET));
		value->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
		grid->AddView(label, 0, i);
		grid->AddView(value, 1, i);
		fInfoLabels.push_back(label);
		fInfoValues.push_back(value);
	}
	grid->SetColumnWeight(0, 0);
	grid->SetColumnWeight(1, 1);
	BLayoutBuilder::Group<>(page, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.Add(table)
		.AddGlue();
	return page;
}


// #pragma mark - values


void
Inspector::SetAdjustments(const Adjustments& adjustments, bool enabled)
{
	const float values[] = { adjustments.exposure / 2, adjustments.contrast,
		adjustments.highlights, adjustments.shadows, adjustments.whites,
		adjustments.blacks, adjustments.saturation, adjustments.warmth,
		adjustments.tint, adjustments.sharpness };
	for (size_t i = 0; i < fSliders.size(); i++) {
		int32 value = (int32)roundf(values[i] * 100);
		if (fSliders[i]->Value() != value)
			fSliders[i]->SetValue(value);
		fSliders[i]->SetEnabled(enabled);
	}
	fReset->SetEnabled(enabled && !adjustments.IsNeutral());
	if (BView* view = FindView("enhance"))
		((BButton*)view)->SetEnabled(enabled);
}


Adjustments
Inspector::GetAdjustments() const
{
	Adjustments adjustments;
	float* const values[] = { &adjustments.exposure, &adjustments.contrast,
		&adjustments.highlights, &adjustments.shadows, &adjustments.whites,
		&adjustments.blacks, &adjustments.saturation, &adjustments.warmth,
		&adjustments.tint, &adjustments.sharpness };
	for (size_t i = 0; i < fSliders.size(); i++)
		*values[i] = fSliders[i]->Value() / 100.0f;
	adjustments.exposure *= 2;
	return adjustments;
}


void
Inspector::SetEffect(const Effect& effect, bool enabled)
{
	BMenu* menu = fEffectField->Menu();
	for (int32 i = 0; BMenuItem* item = menu->ItemAt(i); i++) {
		if (item->Message() != NULL && item->Message()->GetInt32("effect", -1)
				== effect.type)
			item->SetMarked(true);
	}
	fEffectField->SetEnabled(enabled);

	int32 minimum = effect.WorksBothWays() ? -100 : 0;
	int32 strength = (int32)round(effect.strength * 100);
	int32 low;
	int32 high;
	fStrength->GetLimits(&low, &high);
	if (low != minimum)
		fStrength->SetLimits(minimum, 100);
	if (fStrength->Value() != strength)
		fStrength->SetValue(strength);
	int32 size = (int32)round(effect.size * 100);
	if (fSize->Value() != size)
		fSize->SetValue(size);
	fStrength->SetEnabled(enabled && effect.HasStrength());
	fSize->SetEnabled(enabled && effect.HasSize());
	if (strcmp(fHint->Text(), effect_hint(effect.type)) != 0)
		fHint->SetText(effect_hint(effect.type));
	fCancelEffect->SetEnabled(enabled && effect.type != kEffectNone);
	fApplyEffect->SetEnabled(enabled && !effect.IsNeutral());
}


double
Inspector::EffectStrength() const
{
	return fStrength->Value() / 100.0;
}


double
Inspector::EffectSize() const
{
	return fSize->Value() / 100.0;
}


static BString
size_text(int32 width, int32 height)
{
	BNumberFormat format;
	BString widthText;
	BString heightText;
	format.Format(widthText, width);
	format.Format(heightText, height);
	BString text;
	text.SetToFormat("%s × %s", widthText.String(), heightText.String());
	return text;
}


void
Inspector::SetCrop(const PixelRect& area, bool enabled)
{
	fCropSize->SetText(enabled ? size_text(area.Width(),
		area.Height()).String() : "");
	fApplyCrop->SetEnabled(enabled && !area.IsEmpty());
}


void
Inspector::_SetInfoLine(int32 index, const char* text)
{
	bool hasText = text != NULL && text[0] != '\0';
	fInfoValues[index]->SetText(hasText ? text : "");
	fInfoValues[index]->SetToolTip(hasText ? text : (const char*)NULL);
	// lines without a value take no room
	for (BView* view : { (BView*)fInfoLabels[index],
			(BView*)fInfoValues[index] }) {
		if (hasText && view->IsHidden(view))
			view->Show();
		else if (!hasText && !view->IsHidden(view))
			view->Hide();
	}
}


void
Inspector::SetInfo(const LoadedImage* image, const char* name, int32 width,
	int32 height)
{
	_SetInfoLine(kInfoName, name);
	if (image == NULL) {
		for (int32 i = kInfoKind; i < kInfoLineCount; i++)
			_SetInfoLine(i, NULL);
		return;
	}
	const PhotoInfo& photo = image->info;
	_SetInfoLine(kInfoKind, image->type.String());

	BString text = size_text(width, height);
	double megapixels = (double)width * height / 1000000;
	if (megapixels >= 0.95) {
		BString number;
		BNumberFormat format;
		format.SetPrecision(1);
		format.Format(number, megapixels);
		text << " (" << number << " MP)";
	}
	_SetInfoLine(kInfoDimensions, text.String());
	char size[64];
	_SetInfoLine(kInfoSize, string_for_size(image->size, size,
		sizeof(size)));
	text = "";
	BDateTimeFormat().Format(text, image->modified, B_MEDIUM_DATE_FORMAT,
		B_SHORT_TIME_FORMAT);
	_SetInfoLine(kInfoModified, text.String());

	// many models repeat the maker
	text = photo.model.c_str();
	if (!photo.make.empty()) {
		BString make(photo.make.c_str());
		int32 space = make.FindFirst(' ');
		BString first(make);
		if (space > 0)
			first.Truncate(space);
		if (text.IFindFirst(first) < 0)
			text.Prepend(make << " ");
	}
	text.Trim();
	_SetInfoLine(kInfoCamera, text.String());
	_SetInfoLine(kInfoLens, photo.lens.c_str());

	text = "";
	int year, month, day, hour, minute, second;
	if (sscanf(photo.dateTaken.c_str(), "%d:%d:%d %d:%d:%d", &year, &month,
			&day, &hour, &minute, &second) == 6 && year > 1800) {
		// the camera's clock, as it was: no time zone is known
		struct tm time = {};
		time.tm_year = year - 1900;
		time.tm_mon = month - 1;
		time.tm_mday = day;
		time.tm_hour = hour;
		time.tm_min = minute;
		time.tm_sec = second;
		time.tm_isdst = -1;
		BDateTimeFormat().Format(text, mktime(&time), B_MEDIUM_DATE_FORMAT,
			B_SHORT_TIME_FORMAT);
	}
	_SetInfoLine(kInfoTaken, text.String());

	text = "";
	if (photo.exposureTime > 0) {
		if (photo.exposureTime < 0.4) {
			text.SetToFormat(B_TRANSLATE_COMMENT("1/%d s",
				"exposure time in seconds"),
				(int)(1 / photo.exposureTime + 0.5));
		} else {
			text.SetToFormat(B_TRANSLATE_COMMENT("%g s",
				"exposure time in seconds"), photo.exposureTime);
		}
	}
	if (photo.aperture > 0) {
		BString aperture;
		aperture.SetToFormat("%sf/%g", text.IsEmpty() ? "" : ", ",
			round(photo.aperture * 10) / 10);
		text << aperture;
	}
	if (photo.exposureBias != 0) {
		BString bias;
		bias.SetToFormat(", %+.1f EV", photo.exposureBias);
		text << bias;
	}
	_SetInfoLine(kInfoExposure, text.String());

	text = "";
	if (photo.iso > 0)
		text << "ISO " << photo.iso;
	_SetInfoLine(kInfoSensitivity, text.String());

	text = "";
	if (photo.focalLength > 0) {
		text.SetToFormat("%g mm", round(photo.focalLength * 10) / 10);
		if (photo.focalLength35mm > 0
			&& photo.focalLength35mm != (int)round(photo.focalLength)) {
			BString equivalent;
			equivalent.SetToFormat(B_TRANSLATE_COMMENT(" (as %d mm)",
				"focal length on a 35 mm camera"), photo.focalLength35mm);
			text << equivalent;
		}
	}
	_SetInfoLine(kInfoFocalLength, text.String());
}
