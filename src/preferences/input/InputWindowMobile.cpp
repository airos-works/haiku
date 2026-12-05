/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


//! The touch layout of Input under air/OS Mobile (see MobileKit.h).


#include "InputWindow.h"

#include <CardLayout.h>
#include <Catalog.h>

#include <memory>

#include "InputConstants.h"
#include "InputDeviceView.h"
#include "InputKeyboard.h"
#include "InputMouse.h"
#include "InputTouchpadPrefView.h"
#include "SettingsView.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Input mobile"


using namespace BMobileKit::Settings;


//! The button number (1-6) a mouse button acts as.
static int32
mapping_number(uint32 mapping)
{
	int32 number = 1;
	while (mapping > 1) {
		mapping >>= 1;
		number++;
	}
	return number;
}


//! The name of a mouse button by its place on the mouse.
static BString
button_name(int32 type, int32 place)
{
	if (type == 1)
		return B_TRANSLATE("Button");
	if (place == 0)
		return B_TRANSLATE("Left button");
	if (type == 2 && place == 1)
		return B_TRANSLATE("Right button");
	if (place == 1)
		return B_TRANSLATE("Middle button");
	if (place == 2)
		return B_TRANSLATE("Right button");
	BString name(B_TRANSLATE("Button %number%"));
	BString number;
	number << place + 1;
	name.ReplaceFirst("%number%", number);
	return name;
}


//! The mouse button at a place on the mouse (as MouseView numbers them).
static int32
button_at(int32 type, int32 place)
{
	if (type >= 3 && place == 1)
		return 2;
	if (type >= 3 && place == 2)
		return 1;
	return place;
}


void
InputWindow::_SetMobileView(bool mobile)
{
	if (mobile) {
		if (fNavigator == NULL) {
			fNavigator = new FormNavigator(B_TRANSLATE_SYSTEM_NAME("Input"),
				[this]() { return _MobileRoot(); });
		}
		fMobileMode.Enter(this, fNavigator);
		fNavigator->Refresh();
	} else
		fMobileMode.Leave();
}


int32
InputWindow::_DeviceIndex(const char* name)
{
	for (int32 i = 0; i < fDeviceListView->CountItems(); i++) {
		DeviceListItemView* item
			= dynamic_cast<DeviceListItemView*>(fDeviceListView->ItemAt(i));
		if (item != NULL && strcmp(item->Label(), name) == 0)
			return i;
	}
	return -1;
}


/*!	Shows a device's settings in the desktop layout too: the window passes
	the controls' messages on to the device shown.
*/
void
InputWindow::_ShowDevice(const char* name)
{
	int32 index = _DeviceIndex(name);
	if (index < 0 || fCardView->CardLayout()->VisibleIndex() == index)
		return;
	fDeviceListView->Select(index);
	fCardView->CardLayout()->SetVisibleItem(index);
}


FormPage*
InputWindow::_MobileRoot()
{
	return new FormPage(B_TRANSLATE_SYSTEM_NAME("Input"),
		[this](FormPage* page) {
		struct Kind {
			const char* heading;
			const char* detail;
		};
		const Kind kinds[] = {
			{ B_TRANSLATE("Mice and tablets"), B_TRANSLATE("Mouse") },
			{ B_TRANSLATE("Touchpads"), B_TRANSLATE("Touchpad") },
			{ B_TRANSLATE("Keyboards"), B_TRANSLATE("Keyboard") },
		};
		for (int32 kind = 0; kind < 3; kind++) {
			bool first = true;
			for (int32 i = 0; i < fDeviceListView->CountItems(); i++) {
				DeviceListItemView* item = dynamic_cast<DeviceListItemView*>(
					fDeviceListView->ItemAt(i));
				BView* card = fCardView->ChildAt(i);
				if (item == NULL || card == NULL)
					continue;
				int32 cardKind = dynamic_cast<TouchpadPrefView*>(card) != NULL
					? 1 : dynamic_cast<InputKeyboard*>(card) != NULL ? 2 : 0;
				if (cardKind != kind)
					continue;
				if (first)
					page->AddSection(kinds[kind].heading);
				first = false;
				BString name(item->Label());
				BString detail(kinds[kind].detail);
				if (kind == 0 && name.IFindFirst("tablet") >= 0)
					detail = B_TRANSLATE("Tablet");
				page->AddLink(name.String(),
					[this, name]() {
						return _MobileDevicePage(name.String());
					},
					[detail]() { return detail; });
			}
		}
		if (fDeviceListView->CountItems() == 0)
			page->AddText(B_TRANSLATE("No input devices were found."));
		page->AddSpace();
	});
}


FormPage*
InputWindow::_MobileDevicePage(const char* name)
{
	BString deviceName(name);
	return new FormPage(name, [this, deviceName](FormPage* page) {
		int32 index = _DeviceIndex(deviceName.String());
		BView* card = index >= 0 ? fCardView->ChildAt(index) : NULL;
		if (card == NULL) {
			page->AddText(B_TRANSLATE("This device is no longer connected."));
			return;
		}

		// the settings of the device shown get the controls' messages
		page->AddUpdate([this, deviceName]() {
			_ShowDevice(deviceName.String());
		});

		if (InputMouse* mouse = dynamic_cast<InputMouse*>(card)) {
			SettingsView* view = mouse->fSettingsView;
			page->AddSection(B_TRANSLATE("Buttons"));
			AddMirrorMenu(page, view->fTypeMenu->MenuField());
			page->AddLink(B_TRANSLATE("Button mapping"),
				[this, deviceName]() {
					return _MobileButtonsPage(deviceName.String());
				});

			page->AddSection(B_TRANSLATE("Speed"));
			AddMirrorSlider(page, view->fClickSpeedSlider, NULL, false);
			AddMirrorSlider(page, view->fMouseSpeedSlider, NULL, false);
			AddMirrorSlider(page, view->fAccelerationSlider, NULL, false);

			page->AddSection(B_TRANSLATE("Windows"));
			AddMirrorMenu(page, view->fFocusMenu->MenuField());
			AddMirrorSwitch(page, view->fAcceptFirstClickBox);

			page->AddSection();
			AddMirrorButton(page, mouse->fDefaultsButton);
			AddMirrorButton(page, mouse->fRevertButton, NULL, true);
		} else if (TouchpadPrefView* pad
				= dynamic_cast<TouchpadPrefView*>(card)) {
			page->AddSection(B_TRANSLATE("Scrolling"));
			AddMirrorSwitch(page, pad->fTwoFingerBox);
			AddMirrorSwitch(page, pad->fTwoFingerHorizontalBox);
			AddMirrorSwitch(page, pad->fTwoFingerNaturalScrollingBox);
			AddMirrorSwitch(page, pad->fScrollReverseBox);
			AddMirrorSlider(page, pad->fScrollAccelSlider, NULL, false);
			AddMirrorSlider(page, pad->fScrollStepXSlider,
				B_TRANSLATE("Horizontal speed"), false);
			AddMirrorSlider(page, pad->fScrollStepYSlider,
				B_TRANSLATE("Vertical speed"), false);

			page->AddSection(B_TRANSLATE("Pointer"));
			AddMirrorSlider(page, pad->fSpeedSlider, NULL, false);
			AddMirrorSlider(page, pad->fAccelSlider, NULL, false);
			AddMirrorMenu(page, pad->fEdgeMotionOptionPopUp->MenuField());

			page->AddSection(B_TRANSLATE("Tapping and clicking"));
			AddMirrorSlider(page, pad->fTapSlider, NULL, false);
			AddMirrorSwitch(page, pad->fFingerClickBox);
			AddMirrorSwitch(page, pad->fSoftwareButtonAreasBox);
			AddMirrorSlider(page, pad->fPadBlockerSlider, NULL, false);

			page->AddSection();
			AddMirrorButton(page, pad->fDefaultButton);
			AddMirrorButton(page, pad->fRevertButton, NULL, true);
		} else if (InputKeyboard* keyboard
				= dynamic_cast<InputKeyboard*>(card)) {
			KeyboardView* view = keyboard->fSettingsView;

			page->AddSection(B_TRANSLATE("Key repeat"));
			AddMirrorSlider(page, view->fRepeatSlider);
			AddMirrorSlider(page, view->fDelaySlider);
			page->AddTextField(B_TRANSLATE("Typing test area"),
				[this]() { return fMobileTypingTest; },
				[this](const char* text) { fMobileTypingTest = text; });

			page->AddSection();
			AddMirrorButton(page, keyboard->fDefaultsButton);
			AddMirrorButton(page, keyboard->fRevertButton, NULL, true);
		}
		page->AddSpace();
	});
}


//! What each button of a mouse does, as the mouse picture's menus set it.
FormPage*
InputWindow::_MobileButtonsPage(const char* name)
{
	BString deviceName(name);
	return new FormPage(B_TRANSLATE("Button mapping"),
		[this, deviceName](FormPage* page) {
		int32 index = _DeviceIndex(deviceName.String());
		InputMouse* mouse = index >= 0
			? dynamic_cast<InputMouse*>(fCardView->ChildAt(index)) : NULL;
		if (mouse == NULL) {
			page->AddText(B_TRANSLATE("This device is no longer connected."));
			return;
		}
		page->AddUpdate([this, deviceName]() {
			_ShowDevice(deviceName.String());
		});

		MouseSettings* settings = mouse->fSettings;
		int32 type = settings->MouseType();
		for (int32 place = 0; place < type; place++) {
			int32 button = button_at(type, place);
			page->AddSection(button_name(type, place).String());
			for (int32 number = 1; number <= 6; number++) {
				BString title(B_TRANSLATE("Acts as button %number%"));
				BString text;
				text << number;
				title.ReplaceFirst("%number%", text);
				page->AddCheck(title.String(),
					[settings, button, number]() {
						return mapping_number(settings->Mapping(button))
							== number;
					},
					[this, mouse, button, number]() {
						BMessage message(kMsgMouseMap);
						message.AddInt32("button", button);
						message.AddInt32("index", number - 1);
						PostMessage(&message, mouse);
					});
			}
		}
		page->AddText(B_TRANSLATE("Most applications use button 1 to "
			"select, 2 for a context menu and 3 to paste."));
		page->AddSpace();
	});
}
