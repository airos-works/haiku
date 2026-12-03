/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */

/*	The touch layout of the Screen preferences, for air/OS Mobile, after the
	iPhone's Settings. The first page has the displays (one row each), dark
	mode, the background, brightness, what tablet mode shows, the
	workspaces, and Apply, Revert and Defaults; a display's page has its
	resolution, refresh rate, colours, scale, whether it is on and the main
	one, and what is known about it. On a tablet the first page is a column
	on the left and the display on show is on the right. Every row goes
	through the desktop window's controls and messages, so changes are
	applied, confirmed and reverted as on the desktop.
*/


#include "ScreenWindow.h"

#include <Button.h>
#include <Catalog.h>
#include <CheckBox.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <PopUpMenu.h>
#include <Screen.h>
#include <Slider.h>
#include <Spinner.h>
#include <StringView.h>

#include <TabletModeSettings.h>

#include "Constants.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Screen mobile"


using namespace BMobilePreferences;


static const uint32 kMobileOpen = 'msOp';		// "page", "title"
static const uint32 kMobileDisplay = 'msDs';	// "id"
static const uint32 kMobileMenu = 'msMn';		// "menu", "item"
static const uint32 kMobileToggle = 'msTg';		// "control"
static const uint32 kMobileBrightness = 'msBr';	// "value", 0 to 255
static const uint32 kMobileTablet = 'msTb';		// "view"
static const uint32 kMobileWorkspaces = 'msWs';	// "columns" or "rows"
static const uint32 kMobileCommand = 'msCm';	// "command"


static BMessage*
open_message(const char* page, const char* title)
{
	BMessage* message = new BMessage(kMobileOpen);
	message->AddString("page", page);
	message->AddString("title", title);
	return message;
}


static BMessage*
toggle_message(BCheckBox* control)
{
	BMessage* message = new BMessage(kMobileToggle);
	message->AddPointer("control", control);
	return message;
}


static BMessage*
command_message(uint32 command)
{
	BMessage* message = new BMessage(kMobileCommand);
	message->AddInt32("command", command);
	return message;
}


static const char*
marked_label(BMenu* menu)
{
	BMenuItem* item = menu->FindMarked();
	if (item != NULL)
		return item->Label();
	// a menu field shows what it was set to even with nothing marked
	return menu->Superitem() != NULL ? menu->Superitem()->Label() : "";
}


static bool
shown(BView* view)
{
	return !view->IsHidden(view);
}


void
ScreenWindow::_BuildMobile()
{
	fMobile = new Navigator("mobile", true);
	fMobile->SetRoot(_NewPage("root", B_TRANSLATE_SYSTEM_NAME("Screen")));
	fMobile->SetDefaultDetail([this]() {
		Page* page = _NewPage("display", "");
		_BuildPage(page);
		return page;
	});
	fMobile->Hide();
}


void
ScreenWindow::_SetMobileView(bool mobile)
{
	if (!fPresentation.Set(this, fDesktop, fMobile, mobile))
		return;
	if (mobile) {
		fMobile->PopToRoot();
		_RefreshMobile();
	}
}


void
ScreenWindow::_RefreshMobile()
{
	if (!fPresentation.IsMobile())
		return;
	fMobile->ForEachPage([this](Page* page) { _BuildPage(page); });
}


Page*
ScreenWindow::_NewPage(const char* id, const char* title)
{
	Page* page = new Page(id, title);
	BString name(id);
	if (name == "root") {
		page->AddBarView(new BMobileKit::MetalButton("apply",
			B_TRANSLATE("Apply"), command_message(BUTTON_APPLY_MSG)));
	}
	return page;
}


void
ScreenWindow::_BuildPage(Page* page)
{
	BString id(page->Id());
	TableView* table = page->Table();
	table->RemoveRows();

	if (BControl* apply = dynamic_cast<BControl*>(page->FindView("apply")))
		apply->SetEnabled(fApplyButton->IsEnabled());

	display_state* selected = _SelectedDisplay();

	if (id == "root") {
		int32 connected = 0;
		for (int32 i = 0; i < fPendingLayout.CountDisplays(); i++) {
			if (fPendingLayout.DisplayAt(i)->connected)
				connected++;
		}

		AddHeader(table, connected > 1 ? B_TRANSLATE("Displays")
			: B_TRANSLATE("Display"));
		for (int32 i = 0; i < fPendingLayout.CountDisplays(); i++) {
			display_state* display = fPendingLayout.DisplayAt(i);
			if (!display->connected)
				continue;
			BString title, subtitle;
			_DisplayTitle(*display, title, subtitle);
			BString detail;
			if (!display->enabled)
				detail = B_TRANSLATE("Off");
			else {
				detail.SetToFormat("%" B_PRId32 " × %" B_PRId32 ", %"
					B_PRId32 "%%", display->modeWidth, display->modeHeight,
					display->scale);
				if (display->primary && connected > 1)
					detail << ", " << B_TRANSLATE("main display");
			}
			BMessage* message = new BMessage(kMobileDisplay);
			message->AddInt32("id", display->id);
			AddRow(table, title, detail, message);
		}
		if (shown(fMirrorBox)) {
			AddSwitch(table, B_TRANSLATE("Mirror displays"),
				B_TRANSLATE("Every display shows what the main display shows"),
				fMirrorBox->Value() == B_CONTROL_ON, toggle_message(fMirrorBox));
		}
		if (connected > 1) {
			AddSwitch(table, B_TRANSLATE("Maximize to one display"),
				B_TRANSLATE("A maximized window fills the display it is on"),
				fZoomBox->Value() == B_CONTROL_ON, toggle_message(fZoomBox));
			AddRow(table, B_TRANSLATE("Identify displays"), NULL,
				command_message(kMsgIdentifyDisplays), B_ROW_NO_ACCESSORY);
		}

		AddHeader(table, B_TRANSLATE("Appearance"));
		AddSwitch(table, B_TRANSLATE("Dark mode"),
			B_TRANSLATE("Dark windows, menus and controls"),
			fDarkModeBox->Value() == B_CONTROL_ON,
			toggle_message(fDarkModeBox));
		if (fOriginalBrightness >= 0) {
			BString percent;
			percent.SetToFormat("%d%%",
				(int)roundf(fBrightnessSlider->Value() * 100 / 255.0f));
			AddRow(table, B_TRANSLATE("Brightness"), percent,
				open_message("brightness", B_TRANSLATE("Brightness")));
		}
		AddRow(table, B_TRANSLATE("Background"),
			B_TRANSLATE("Opens the Backgrounds preferences"),
			command_message(BUTTON_LAUNCH_BACKGROUNDS_MSG));

		AddHeader(table, B_TRANSLATE("Tablet mode"));
		TabletModeSettings tablet;
		tablet.Load();
		AddRow(table, B_TRANSLATE("In tablet mode"),
			tablet.view == BPrivate::TABLET_VIEW_MOBILE
				? B_TRANSLATE("air/OS Mobile (experimental)")
				: B_TRANSLATE("Desktop"),
			open_message("tablet", B_TRANSLATE("Tablet mode")));
		if (fUprightBox != NULL) {
			AddSwitch(table, B_TRANSLATE("Keep the screen upright"),
				B_TRANSLATE("In tent and tablet modes"),
				fUprightBox->Value() == B_CONTROL_ON,
				toggle_message(fUprightBox));
		} else if (fTabletViewMenu == NULL) {
			AddRow(table, B_TRANSLATE("No tablet mode sensor"),
				B_TRANSLATE("This computer does not tell when it is folded"),
				NULL);
		}

		AddHeader(table, B_TRANSLATE("Workspaces"));
		BString value;
		value << fColumnsControl->Value();
		AddRow(table, B_TRANSLATE("Columns"), value,
			open_message("columns", B_TRANSLATE("Columns")));
		value = "";
		value << fRowsControl->Value();
		AddRow(table, B_TRANSLATE("Rows"), value,
			open_message("rows", B_TRANSLATE("Rows")));

		AddHeader(table, B_TRANSLATE("Changes"));
		if (fApplyButton->IsEnabled()) {
			AddRow(table, B_TRANSLATE("Apply"),
				B_TRANSLATE("Try the new settings, then keep or undo them"),
				command_message(BUTTON_APPLY_MSG), B_ROW_NO_ACCESSORY);
		}
		if (fRevertButton->IsEnabled()) {
			AddRow(table, B_TRANSLATE("Revert"),
				B_TRANSLATE("Back to the settings from when this opened"),
				command_message(BUTTON_REVERT_MSG), B_ROW_NO_ACCESSORY);
		}
		AddRow(table, B_TRANSLATE("Defaults"), NULL,
			command_message(BUTTON_DEFAULTS_MSG), B_ROW_NO_ACCESSORY);
		return;
	}

	if (selected == NULL)
		return;

	if (id == "display") {
		BString title, subtitle;
		_DisplayTitle(*selected, title, subtitle);
		page->SetTitle(title);
		AddRow(table, title, subtitle, NULL);

		AddHeader(table, B_TRANSLATE("Mode"));
		if (selected->enabled) {
			AddRow(table, B_TRANSLATE("Resolution"),
				marked_label(fResolutionMenu),
				open_message("resolution", B_TRANSLATE("Resolution")));
			if (shown(fRefreshField) && fRefreshField->IsEnabled()) {
				AddRow(table, B_TRANSLATE("Refresh rate"),
					marked_label(fRefreshMenu),
					open_message("refresh", B_TRANSLATE("Refresh rate")));
			}
			if (shown(fColorsField)) {
				AddRow(table, B_TRANSLATE("Colors"), marked_label(fColorsMenu),
					open_message("colors", B_TRANSLATE("Colors")));
			}
			if (fScaleField->IsEnabled()) {
				AddRow(table, B_TRANSLATE("Scale"), marked_label(fScaleMenu),
					open_message("scale", B_TRANSLATE("Scale")));
			}
			struct {
				BMenuField* field;
				const char* page;
				const char* title;
			} const extras[] = {
				{ fCombineField, "combine", B_TRANSLATE("Combine displays") },
				{ fSwapDisplaysField, "swap", B_TRANSLATE("Swap displays") },
				{ fUseLaptopPanelField, "laptop",
					B_TRANSLATE("Use laptop panel") },
				{ fTVStandardField, "tv", B_TRANSLATE("Video format") }
			};
			for (const auto& extra : extras) {
				if (!shown(extra.field))
					continue;
				AddRow(table, extra.title, marked_label(extra.field->Menu()),
					open_message(extra.page, extra.title));
			}
			if (shown(fWorkspaceField)) {
				AddRow(table, B_TRANSLATE("Apply to"),
					marked_label(fWorkspaceField->Menu()),
					open_message("workspace", B_TRANSLATE("Apply to")));
			}
		}
		if (fHasLayout) {
			if (fEnabledBox->IsEnabled() || !selected->enabled) {
				AddSwitch(table, B_TRANSLATE("Enabled"), NULL,
					fEnabledBox->Value() == B_CONTROL_ON,
					toggle_message(fEnabledBox));
			}
			if (selected->enabled && fPendingLayout.CountEnabled() > 1) {
				AddSwitch(table, B_TRANSLATE("Main display"),
					B_TRANSLATE("The one with the Deskbar"),
					fPrimaryBox->Value() == B_CONTROL_ON,
					fPrimaryBox->IsEnabled()
						? toggle_message(fPrimaryBox) : NULL);
			}
		}

		struct {
			BStringView* label;
			BStringView* value;
		} const info[] = {
			{ fConnectorLabel, fConnectorView },
			{ fSerialLabel, fSerialView },
			{ fManufacturedLabel, fManufacturedView },
			{ fSizeLabel, fSizeView },
			{ fDeviceLabel, fDeviceInfo }
		};
		bool header = false;
		for (const auto& line : info) {
			if (!shown(line.value) || line.value->Text() == NULL
				|| line.value->Text()[0] == '\0') {
				continue;
			}
			if (!header) {
				AddHeader(table, B_TRANSLATE("Information"));
				header = true;
			}
			BString label(line.label->Text());
			label.RemoveLast(":");
			AddRow(table, label, line.value->Text(), NULL);
		}
		return;
	}

	// pages of choices
	struct {
		const char* page;
		BMenu* menu;
		const char* header;
	} const menus[] = {
		{ "resolution", fResolutionMenu, B_TRANSLATE("Resolution") },
		{ "refresh", fRefreshMenu, B_TRANSLATE("Refresh rate") },
		{ "colors", fColorsMenu, B_TRANSLATE("Colors") },
		{ "scale", fScaleMenu, B_TRANSLATE("Scale") },
		{ "combine", fCombineMenu, B_TRANSLATE("Combine displays") },
		{ "swap", fSwapDisplaysMenu, B_TRANSLATE("Swap displays") },
		{ "laptop", fUseLaptopPanelMenu, B_TRANSLATE("Use laptop panel") },
		{ "tv", fTVStandardMenu, B_TRANSLATE("Video format") },
		{ "workspace", fWorkspaceField->Menu(), B_TRANSLATE("Apply to") }
	};
	for (const auto& choice : menus) {
		if (id != choice.page)
			continue;
		BString title, subtitle;
		_DisplayTitle(*selected, title, subtitle);
		AddHeader(table, title);
		// (the "Other…" refresh rate is a desktop dialog)
		AddMenuChoices(table, choice.menu, kMobileMenu,
			POP_OTHER_REFRESH_MSG);
		if (id == "resolution" || id == "refresh" || id == "colors"
			|| id == "scale") {
			AddRow(table, B_TRANSLATE("Apply to see the change"),
				B_TRANSLATE("The screen asks whether to keep it"), NULL);
		}
		return;
	}

	if (id == "brightness") {
		AddHeader(table, B_TRANSLATE("Brightness"));
		int32 current = (int32)roundf(fBrightnessSlider->Value() * 100
			/ 255.0f);
		for (int32 percent = 100; percent >= 10; percent -= 10) {
			BString label;
			label.SetToFormat("%d%%", (int)percent);
			BMessage* message = new BMessage(kMobileBrightness);
			message->AddInt32("value", (int32)roundf(percent * 2.55f));
			AddChoice(table, label, current > percent - 10
				&& current <= percent, message);
		}
		return;
	}

	if (id == "tablet") {
		TabletModeSettings tablet;
		tablet.Load();
		AddHeader(table, B_TRANSLATE("When the keyboard is folded away"));
		BMessage* message = new BMessage(kMobileTablet);
		message->AddInt32("view", BPrivate::TABLET_VIEW_DESKTOP);
		AddChoice(table, B_TRANSLATE("Desktop"),
			tablet.view == BPrivate::TABLET_VIEW_DESKTOP, message,
			B_TRANSLATE("The desktop as it is"));
		message = new BMessage(kMobileTablet);
		message->AddInt32("view", BPrivate::TABLET_VIEW_MOBILE);
		AddChoice(table, B_TRANSLATE("air/OS Mobile (experimental)"),
			tablet.view == BPrivate::TABLET_VIEW_MOBILE, message,
			B_TRANSLATE("A home screen, full-screen apps and a keyboard on "
				"the screen"));
		return;
	}

	if (id == "columns" || id == "rows") {
		BSpinner* spinner = id == "columns" ? fColumnsControl : fRowsControl;
		AddHeader(table, id == "columns" ? B_TRANSLATE("Workspace columns")
			: B_TRANSLATE("Workspace rows"));
		for (int32 value = 1; value <= std::min((int32)8,
				spinner->MaxValue()); value++) {
			BString label;
			label << value;
			BMessage* message = new BMessage(kMobileWorkspaces);
			message->AddInt32(id, value);
			AddChoice(table, label, spinner->Value() == value, message);
		}
		return;
	}
}


bool
ScreenWindow::_MobileMessage(BMessage* message)
{
	switch (message->what) {
		case BMobileKit::B_MOBILE_VIEW_CHANGED:
			_SetMobileView(message->GetBool("mobile", false));
			return true;

		case kMobileOpen:
		case kMobileDisplay:
		{
			if (message->what == kMobileDisplay)
				_SelectDisplay(message->GetInt32("id", -1));

			// opened from the page whose table sent it
			Page* from = NULL;
			BView* source = NULL;
			if (message->FindPointer("source", (void**)&source) == B_OK) {
				fMobile->ForEachPage([&](Page* page) {
					if (page->Table() == source)
						from = page;
				});
			}
			Page* page = message->what == kMobileDisplay
				? _NewPage("display", "")
				: _NewPage(message->GetString("page", ""),
					message->GetString("title", ""));
			fMobile->Push(page, from);
			_BuildPage(page);
			return true;
		}

		case kMobileMenu:
			InvokeMenuChoice(message);
			fMobile->Back(fMobile->TopPage());
			return true;

		case kMobileToggle:
		{
			BCheckBox* control = NULL;
			if (message->FindPointer("control", (void**)&control) != B_OK
				|| control == NULL || !control->IsEnabled()) {
				return true;
			}
			control->SetValue(control->Value() == B_CONTROL_ON
				? B_CONTROL_OFF : B_CONTROL_ON);
			// as a click on it: its message comes here
			control->Invoke();
			// (some of them change nothing that refreshes the pages)
			PostMessage(WORKSPACE_CHECK_MSG);
			return true;
		}

		case kMobileBrightness:
		{
			int32 value = message->GetInt32("value", 255);
			fBrightnessSlider->SetValue(value);
			BMessage changed(SLIDER_BRIGHTNESS_MSG);
			changed.AddInt32("be:value", value);
			MessageReceived(&changed);
			fMobile->Back(fMobile->TopPage());
			return true;
		}

		case kMobileTablet:
		{
			BMessage changed(kMsgTabletView);
			changed.AddInt32("view", message->GetInt32("view", 0));
			MessageReceived(&changed);
			if (fTabletViewMenu != NULL) {
				BMenuItem* item = fTabletViewMenu->ItemAt(
					message->GetInt32("view", 0));
				if (item != NULL)
					item->SetMarked(true);
			}
			fMobile->Back(fMobile->TopPage());
			_RefreshMobile();
			return true;
		}

		case kMobileWorkspaces:
		{
			int32 value;
			BMessage changed;
			if (message->FindInt32("columns", &value) == B_OK) {
				fColumnsControl->SetValue(value);
				changed.what = kMsgWorkspaceColumnsChanged;
			} else if (message->FindInt32("rows", &value) == B_OK) {
				fRowsControl->SetValue(value);
				changed.what = kMsgWorkspaceRowsChanged;
			} else
				return true;
			MessageReceived(&changed);
			fMobile->Back(fMobile->TopPage());
			return true;
		}

		case kMobileCommand:
			PostMessage(message->GetInt32("command", 0));
			return true;
	}
	return false;
}
