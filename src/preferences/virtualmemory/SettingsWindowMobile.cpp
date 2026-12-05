/*
 * Copyright 2026, air/OS. Distributed under the MIT License.
 *
 * The touch presentation of VirtualMemory under air/OS Mobile: one settings
 * page of grouped rows, and a page with the swap file size slider. The rows
 * work the desktop controls, so SettingsWindow's own handlers apply every
 * change.
 */


#include "SettingsWindow.h"

#include <Catalog.h>
#include <CheckBox.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <PopUpMenu.h>
#include <StringForSize.h>
#include <StringView.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "SettingsWindow"


using namespace BMobileKit;
using namespace BMobileKit::Settings;


static const uint32 kMsgMobileBack = 'mBak';
static const uint32 kMsgMobileEnabled = 'mEna';
static const uint32 kMsgMobileAutomatic = 'mAut';
static const uint32 kMsgMobileVolume = 'mVol';
static const uint32 kMsgMobileVolumeChosen = 'mVoc';
static const uint32 kMsgMobileSize = 'mSiz';
static const uint32 kMsgMobileSizeChanged = 'mSic';
static const uint32 kMsgMobileSizePreset = 'mSip';


void
SettingsWindow::_SetMobileView(bool mobile)
{
	if (mobile == fPresentation.IsMobile())
		return;

	if (mobile) {
		fPresentation.EnterOwned(this, _BuildMobileView());
		_UpdateMobile();
	} else {
		fMobileNavigation = NULL;
		fMobileTable = NULL;
		fMobileSizeSlider = NULL;
		fMobileSizeTable = NULL;
		fPresentation.Leave();
	}
}


BView*
SettingsWindow::_BuildMobileView()
{
	fMobileNavigation = new NavigationView("mobile");
	SettingsPage* page = new SettingsPage("root",
		B_TRANSLATE_SYSTEM_NAME("VirtualMemory"));
	fMobileTable = page->SetTable();
	fMobileNavigation->Push(page);
	return fMobileNavigation;
}


void
SettingsWindow::_UpdateMobile()
{
	if (fMobileTable == NULL)
		return;

	TableRefill refill(fMobileTable);
	TableView* table = fMobileTable;
	bool enabled = fSettings.SwapEnabled();
	bool automatic = fSwapAutomaticCheckBox->Value() == B_CONTROL_ON;

	AddHeader(table, B_TRANSLATE("Virtual memory"));
	AddSwitch(table, B_TRANSLATE("Enable virtual memory"), enabled,
		new BMessage(kMsgMobileEnabled));
	if (!fSwapUsage.IsEmpty())
		AddRow(table, RowTitle(B_TRANSLATE("Current Swap:")), fSwapUsage,
			NULL);

	if (enabled) {
		AddHeader(table, B_TRANSLATE("Swap file"));
		AddSwitch(table, B_TRANSLATE("Automatic swap management"), automatic,
			new BMessage(kMsgMobileAutomatic));
		if (!automatic) {
			BMenuItem* marked = fVolumeMenuField->Menu()->FindMarked();
			AddRow(table, RowTitle(B_TRANSLATE("Use volume:")),
				marked != NULL ? marked->Label() : "",
				new BMessage(kMsgMobileVolume), B_ROW_CHEVRON);
			char size[64];
			AddRow(table, RowTitle(B_TRANSLATE("Requested swap file size:")),
				string_for_size((off_t)fSizeSlider->Value() * kMegaByte, size,
					sizeof(size)),
				new BMessage(kMsgMobileSize), B_ROW_CHEVRON);
		}
	}

	if (fSettings.IsRevertable())
		AddHeader(table, B_TRANSLATE("Changes will take effect upon reboot."));
	if (fSettings.IsDefaultable())
		AddRow(table, B_TRANSLATE("Defaults"), NULL, new BMessage(kMsgDefaults));
	if (fSettings.IsRevertable())
		AddRow(table, B_TRANSLATE("Revert"), NULL, new BMessage(kMsgRevert));

	if (fMobileSizeSlider != NULL) {
		fMobileSizeSlider->SetEnabled(fSizeSlider->IsEnabled());
		int32 minimum, maximum;
		fSizeSlider->GetLimits(&minimum, &maximum);
		fMobileSizeSlider->SetLimits(minimum, maximum);
		fMobileSizeSlider->SetLimitLabels(fSizeSlider->MinLimitLabel(),
			fSizeSlider->MaxLimitLabel());
		fMobileSizeSlider->SetValue(fSizeSlider->Value());
	}

	if (fMobileSizeTable != NULL) {
		// Sizes a finger can pick, as well as the slider
		TableRefill sizeRefill(fMobileSizeTable);
		AddHeader(fMobileSizeTable, B_TRANSLATE("Sizes"));
		int32 minimum, maximum;
		fSizeSlider->GetLimits(&minimum, &maximum);
		for (int32 size = 256; size <= maximum; size *= 2) {
			if (size < minimum)
				continue;
			char label[64];
			BMessage* message = new BMessage(kMsgMobileSizePreset);
			message->AddInt32("size", size);
			AddRow(fMobileSizeTable, string_for_size((off_t)size * kMegaByte,
				label, sizeof(label)), NULL, message,
				fSizeSlider->Value() == size ? B_ROW_CHECK : B_ROW_NO_ACCESSORY);
		}
	}
}


void
SettingsWindow::_PushSizePage()
{
	SettingsPage* page = new SettingsPage("size",
		B_TRANSLATE("Swap file size"),
		B_TRANSLATE_SYSTEM_NAME("VirtualMemory"),
		new BMessage(kMsgMobileBack));

	fMobileSizeSlider = new SizeSlider("mobile size slider",
		B_TRANSLATE("Requested swap file size:"),
		new BMessage(kMsgMobileSizeChanged), 0, 0,
		B_WILL_DRAW | B_FRAME_EVENTS | B_NAVIGABLE);
	fMobileSizeSlider->SetModificationMessage(
		new BMessage(kMsgMobileSizeChanged));

	BStringView* note = new BStringView("note",
		B_TRANSLATE("Changes will take effect upon reboot."));

	fMobileSizeTable = new TableView("sizes");
	BGroupView* content = new BGroupView(B_VERTICAL, 0);
	BLayoutBuilder::Group<>(content)
		.AddGroup(B_VERTICAL)
			.SetInsets(B_USE_WINDOW_SPACING)
			.Add(fMobileSizeSlider)
			.Add(note)
		.End()
		.Add(Scroll("scroll", fMobileSizeTable), 1);
	page->SetContent(content);
	fMobileNavigation->Push(page);
	_UpdateMobile();
}


bool
SettingsWindow::_HandleMobileMessage(BMessage* message)
{
	switch (message->what) {
		case BMobileKit::B_MOBILE_VIEW_CHANGED:
			_SetMobileView(message->GetBool("mobile", false));
			return true;

		case kMsgMobileBack:
			if (fMobileNavigation != NULL && fMobileNavigation->Back()) {
				fMobileSizeSlider = NULL;
				fMobileSizeTable = NULL;
			}
			return true;

		case kMsgMobileEnabled:
			fSwapEnabledCheckBox->SetValue(
				fSwapEnabledCheckBox->Value() == B_CONTROL_ON
					? B_CONTROL_OFF : B_CONTROL_ON);
			PostMessage(kMsgSwapEnabledUpdate);
			return true;

		case kMsgMobileAutomatic:
			fSwapAutomaticCheckBox->SetValue(
				fSwapAutomaticCheckBox->Value() == B_CONTROL_ON
					? B_CONTROL_OFF : B_CONTROL_ON);
			PostMessage(kMsgSwapAutomaticUpdate);
			return true;

		case kMsgMobileVolume:
		{
			ActionSheet* sheet = new ActionSheet(this,
				RowTitle(B_TRANSLATE("Use volume:")));
			BMenu* menu = fVolumeMenuField->Menu();
			for (int32 i = 0; BMenuItem* item = menu->ItemAt(i); i++) {
				BMessage choice(kMsgMobileVolumeChosen);
				choice.AddInt32("item", i);
				sheet->AddAction(item->Label(), choice);
			}
			sheet->Open();
			return true;
		}

		case kMsgMobileVolumeChosen:
		{
			BMenuItem* item = fVolumeMenuField->Menu()->ItemAt(
				message->GetInt32("item", -1));
			if (item != NULL) {
				item->SetMarked(true);
				PostMessage(kMsgVolumeSelected);
			}
			return true;
		}

		case kMsgMobileSize:
			if (fMobileNavigation != NULL && fMobileSizeSlider == NULL)
				_PushSizePage();
			return true;

		case kMsgMobileSizePreset:
			if (fSizeSlider->IsEnabled()) {
				fSizeSlider->SetValue(message->GetInt32("size", 0));
				PostMessage(kMsgSliderUpdate);
			}
			return true;

		case kMsgMobileSizeChanged:
			if (fMobileSizeSlider != NULL
				&& fMobileSizeSlider->Value() != fSizeSlider->Value()) {
				fSizeSlider->SetValue(fMobileSizeSlider->Value());
				PostMessage(kMsgSliderUpdate);
			}
			return true;
	}
	return false;
}
