/*
 * Copyright 2026, air/OS. Distributed under the MIT License.
 *
 * The touch presentation of DataTranslations under air/OS Mobile. Phone:
 * a list of the translators, tapping one pushes a page with its own
 * settings view. Tablet: the list beside the settings of the chosen
 * translator. The translators' own configuration views do the work, as in
 * the desktop window.
 */


#include "DataTranslationsWindow.h"

#include <Bitmap.h>
#include <Catalog.h>
#include <Entry.h>
#include <NodeInfo.h>
#include <TextView.h>
#include <TranslatorRoster.h>

#include <AutoDeleter.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "DataTranslations"


using namespace BMobileKit;
using namespace BPrivate::MobilePrefs;


static const uint32 kMsgMobileBack = 'mBak';
static const uint32 kMsgMobileTranslator = 'mTrn';
static const uint32 kMsgMobileInfo = 'mInf';
static const uint32 kMsgMobileRebuild = 'mRbd';


void
DataTranslationsWindow::_SetMobileView(bool mobile)
{
	if (mobile == fPresentation.IsMobile())
		return;

	if (mobile) {
		// open with the translator chosen on the desktop
		int32 shown = -1;
		TranslatorItem* item = fTranslatorListView->TranslatorAt(
			fTranslatorListView->CurrentSelection(0));
		if (item != NULL)
			shown = item->ID();
		fMobileTranslator = -1;
		fPresentation.Enter(this, _BuildMobileView());
		if (shown >= 0)
			_ShowMobileTranslator(shown);
	} else {
		int32 shown = fMobileTranslator;
		fMobileNavigation = NULL;
		fMobileList = NULL;
		fMobileDetailHolder = NULL;
		fPresentation.Leave(this);
		_ReleaseMobileTranslator();
		// and back with the one chosen in the touch view
		for (int32 i = 0; shown >= 0
				&& i < fTranslatorListView->CountItems(); i++) {
			TranslatorItem* item = fTranslatorListView->TranslatorAt(i);
			if (item != NULL && (int32)item->ID() == shown) {
				fTranslatorListView->Select(i);
				fTranslatorListView->ScrollToSelection();
				break;
			}
		}
	}
}


void
DataTranslationsWindow::FrameResized(float width, float height)
{
	BWindow::FrameResized(width, height);
	if (fPresentation.NeedsRebuild(this))
		PostMessage(kMsgMobileRebuild);
}


BView*
DataTranslationsWindow::_BuildMobileView()
{
	bool phone = IsPhone(this);
	SettingsPage* listPage = new SettingsPage("translators",
		B_TRANSLATE_SYSTEM_NAME("DataTranslations"));
	fMobileList = listPage->SetTable();

	BView* root;
	if (phone) {
		fMobileNavigation = new NavigationView("mobile");
		fMobileNavigation->Push(listPage);
		fMobileDetailHolder = NULL;
		root = fMobileNavigation;
	} else {
		fMobileNavigation = NULL;
		fMobileDetailHolder = new NavigationView("detail");
		fMobileDetailHolder->Push(_BuildMobileDetail(fMobileTranslator,
			false));
		root = MakeSplit(listPage, fMobileDetailHolder, Bounds().Width());
	}
	_UpdateMobileList();
	return root;
}


// A page with the settings of the translator `id` (or the panel's
// explanation for -1).
BView*
DataTranslationsWindow::_BuildMobileDetail(int32 id, bool phone)
{
	const char* name = NULL;
	const char* info = NULL;
	int32 version = 0;
	BPath path;
	if (id < 0 || _GetTranslatorInfo(id, name, info, version, path) != B_OK) {
		id = -1;
		name = B_TRANSLATE("Translators");
	}

	SettingsPage* page = new SettingsPage("translator", name,
		phone ? B_TRANSLATE_SYSTEM_NAME("DataTranslations") : NULL,
		phone ? new BMessage(kMsgMobileBack) : NULL);

	BGroupView* content = new BGroupView(B_VERTICAL);
	content->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	content->GroupLayout()->SetInsets(B_USE_WINDOW_SPACING);

	BView* configView = NULL;
	if (id >= 0) {
		page->AddTrailing(new MetalButton("info", B_TRANSLATE("Info"),
			new BMessage(kMsgMobileInfo)));

		BTranslatorRoster* roster = BTranslatorRoster::Default();
		BMessage emptyMessage;
		BRect rect(0.0f, 0.0f, 200.0f, 233.0f);
		if (roster->MakeConfigurationView(id, &emptyMessage, &configView,
				&rect) == B_OK) {
			fMobileRelease = roster->AcquireTranslator(id);
			configView->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		} else
			configView = NULL;
	}

	if (configView != NULL) {
		// The settings view at its own size: it scrolls if it is larger.
		content->GroupLayout()->AddView(configView, 0);
		content->GroupLayout()->AddItem(BSpaceLayoutItem::CreateGlue(), 1);
		page->SetContent(Scrolled("settings", content, phone));
		return page;
	}

	BTextView* text = new BTextView("info text");
	text->MakeEditable(false);
	text->MakeSelectable(false);
	text->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	rgb_color textColor = ui_color(B_PANEL_TEXT_COLOR);
	text->SetFontAndColor(be_plain_font, B_FONT_ALL, &textColor);
	text->SetText(id >= 0
		? B_TRANSLATE("This translator has no settings.")
		: B_TRANSLATE("Use this control panel to set default values for "
			"translators, to be used when no other settings are "
			"specified by an application."));
	content->GroupLayout()->AddView(text, 0);
	content->GroupLayout()->AddItem(BSpaceLayoutItem::CreateGlue(), 1);

	page->SetContent(content);
	return page;
}


void
DataTranslationsWindow::_UpdateMobileList()
{
	if (fMobileList == NULL)
		return;

	TableRefill refill(fMobileList);
	AddHeader(fMobileList, B_TRANSLATE("Translators"));

	bool phone = fMobileNavigation != NULL;
	bool found = false;
	float iconSize = ceilf(be_plain_font->Size() * 2.2f);
	for (int32 i = 0; i < fTranslatorListView->CountItems(); i++) {
		TranslatorItem* item = fTranslatorListView->TranslatorAt(i);
		if (item == NULL)
			continue;

		BMessage* message = new BMessage(kMsgMobileTranslator);
		message->AddInt32("translator", item->ID());
		TableRow* row = AddRow(fMobileList, item->Text(), NULL, message,
			phone ? B_ROW_CHEVRON : B_ROW_NO_ACCESSORY);

		BTranslatorRoster* roster = BTranslatorRoster::Default();
		entry_ref ref;
		if (roster->GetRefFor(item->ID(), &ref) == B_OK) {
			BBitmap icon(BRect(0, 0, iconSize - 1, iconSize - 1), 0,
				B_RGBA32);
			if (BNodeInfo::GetTrackerIcon(&ref, &icon,
					(icon_size)(int32)iconSize) == B_OK)
				row->SetIcon(&icon);
		}

		if ((int32)item->ID() == fMobileTranslator) {
			found = true;
			if (!phone)
				HighlightRow(fMobileList, fMobileList->CountItems() - 1);
		}
	}

	if (fMobileTranslator >= 0 && !found) {
		// the translator on show was removed
		BMessage message(kMsgMobileTranslator);
		message.AddInt32("translator", -1);
		PostMessage(&message);
	}
}


void
DataTranslationsWindow::_ReleaseMobileTranslator()
{
	fMobileTranslator = -1;
	if (fMobileRelease != NULL) {
		fMobileRelease->Release();
		fMobileRelease = NULL;
	}
}


void
DataTranslationsWindow::_ShowMobileTranslator(int32 id)
{
	if (fMobileNavigation != NULL) {
		// phone: back to the list, then push the translator's page
		while (fMobileNavigation->Back())
			;
		_ReleaseMobileTranslator();
		if (id >= 0) {
			fMobileNavigation->Push(_BuildMobileDetail(id, true));
			fMobileTranslator = id;
		}
		return;
	}

	_RebuildMobile(id);
}


// Builds the touch view again for the window's size, showing translator
// `shown`. A tablet is rebuilt for each translator chosen: pages put into a
// card view beside an attached list are not laid out by the layout system.
void
DataTranslationsWindow::_RebuildMobile(int32 shown)
{
	float top = fMobileList != NULL ? fMobileList->Bounds().top : 0;
	BTranslatorReleaseDelegate* previous = fMobileRelease;
	fMobileRelease = NULL;
	bool phone = IsPhone(this);
	fMobileTranslator = phone ? -1 : shown;
	fMobileNavigation = NULL;
	fMobileList = NULL;
	fMobileDetailHolder = NULL;
	fPresentation.Enter(this, _BuildMobileView());
	if (previous != NULL)
		previous->Release();
	if (phone && shown >= 0)
		_ShowMobileTranslator(shown);
	if (fMobileList != NULL && top > 0) {
		UpdateIfNeeded();
		fMobileList->ScrollTo(0, top);
	}
}


bool
DataTranslationsWindow::_HandleMobileMessage(BMessage* message)
{
	switch (message->what) {
		case BMobileKit::B_MOBILE_VIEW_CHANGED:
			_SetMobileView(message->GetBool("mobile", false));
			return true;

		case kMsgMobileRebuild:
			if (fPresentation.NeedsRebuild(this))
				_RebuildMobile(fMobileTranslator);
			return true;

		case kMsgMobileBack:
			if (fMobileNavigation != NULL && fMobileNavigation->Back())
				_ReleaseMobileTranslator();
			return true;

		case kMsgMobileTranslator:
			_ShowMobileTranslator(message->GetInt32("translator", -1));
			return true;

		case kMsgMobileInfo:
			if (fMobileTranslator >= 0)
				_ShowInfoAlert(fMobileTranslator);
			return true;
	}
	return false;
}
