/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


//! The touch layout of Sounds under air/OS Mobile (see MobileKit.h).


#include "HWindow.h"

#include <Button.h>
#include <Catalog.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <Path.h>

#include "HEventList.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Sounds mobile"


using namespace BMobileKit::Settings;


static BString
sound_name(const char* path)
{
	if (path == NULL || path[0] == '\0')
		return BString(B_TRANSLATE("None"));
	return BString(BPath(path).Leaf());
}


void
HWindow::_SetMobileView(bool mobile)
{
	if (mobile) {
		if (fNavigator == NULL) {
			fNavigator = new FormNavigator(B_TRANSLATE_SYSTEM_NAME("Sounds"),
				[this]() { return _MobileRoot(); });
		}
		fMobileMode.Enter(this, fNavigator);
		fNavigator->Refresh();
	} else
		fMobileMode.Leave();
}


FormPage*
HWindow::_MobileRoot()
{
	return new FormPage(B_TRANSLATE_SYSTEM_NAME("Sounds"),
		[this](FormPage* page) {
		page->AddSection(B_TRANSLATE("Events"));
		for (int32 i = 0; i < fEventList->CountRows(); i++) {
			HEventRow* row = dynamic_cast<HEventRow*>(fEventList->RowAt(i));
			if (row == NULL)
				continue;
			BString name(row->Name());
			page->AddLink(row->Name(),
				[this, name]() { return _MobileEventPage(name.String()); },
				[this, name]() {
					HEventRow* row = _FindEvent(name.String());
					return sound_name(row != NULL ? row->Path() : NULL);
				});
		}
		page->AddSpace();
	});
}


HEventRow*
HWindow::_FindEvent(const char* name)
{
	for (int32 i = 0; i < fEventList->CountRows(); i++) {
		HEventRow* row = dynamic_cast<HEventRow*>(fEventList->RowAt(i));
		if (row != NULL && strcmp(row->Name(), name) == 0)
			return row;
	}
	return NULL;
}


FormPage*
HWindow::_MobileEventPage(const char* name)
{
	BString eventName(name);
	return new FormPage(name, [this, eventName](FormPage* page) {
		// The event page works on the desktop list's selection, as the menu
		// and the buttons under the list do: the row is selected as a click
		// would, and again if anything else selected another one.
		page->AddUpdate([this, eventName]() {
			HEventRow* event = _FindEvent(eventName.String());
			if (event == NULL || fEventList->CurrentSelection() == event)
				return;
			fEventList->DeselectAll();
			fEventList->SetFocusRow(event, true);
			fEventList->ScrollTo(event);
		});

		BMenuField* field = dynamic_cast<BMenuField*>(FindView("filemenu"));
		BButton* stop = dynamic_cast<BButton*>(FindView("stop"));
		if (field == NULL)
			return;
		BMenu* menu = field->Menu();

		page->AddSection();
		AddMirrorButton(page, fPlayButton, B_TRANSLATE("Play"));
		if (stop != NULL)
			AddMirrorButton(page, stop, B_TRANSLATE("Stop"));

		page->AddSection(B_TRANSLATE("Sound"));
		BMenuItem* none = NULL;
		BMenuItem* other = NULL;
		for (int32 i = 0; i < menu->CountItems(); i++) {
			BMenuItem* item = menu->ItemAt(i);
			if (item->Message() == NULL)
				continue;
			if (item->Message()->what == M_NONE_MESSAGE)
				none = item;
			else if (item->Message()->what == M_OTHER_MESSAGE)
				other = item;
		}
		if (none != NULL) {
			page->AddCheck(B_TRANSLATE("None"),
				[none]() { return none->IsMarked(); },
				[none]() { InvokeItem(none); });
		}
		for (int32 i = 0; i < menu->CountItems(); i++) {
			BMenuItem* item = menu->ItemAt(i);
			if (item->Message() == NULL
				|| item->Message()->what != M_ITEM_MESSAGE)
				continue;
			page->AddCheck(item->Label(),
				[item]() { return item->IsMarked(); },
				[item]() { InvokeItem(item); });
		}
		if (other != NULL) {
			page->AddSection();
			page->AddRow(B_TRANSLATE("Choose a sound file" B_UTF8_ELLIPSIS),
				[other]() { InvokeItem(other); }, NULL, B_ROW_CHEVRON);
		}
		page->AddSpace();
	});
}
