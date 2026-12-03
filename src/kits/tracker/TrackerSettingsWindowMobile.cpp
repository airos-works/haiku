/*
 * Copyright 2026, air/OS. Distributed under the MIT License.
 *
 * The touch presentation of the Tracker preferences under air/OS Mobile.
 * Phone: the settings pages as a table; a tap pushes the page, whose check
 * boxes, radio buttons, menus, lists and buttons are shown as rows (ON/OFF
 * switches, check marks, value rows with an action sheet). Tablet: the
 * pages beside the chosen one. The rows work the desktop settings views'
 * own controls, so those views apply and save every change.
 */


#include "TrackerSettingsWindow.h"

#include <Catalog.h>
#include <Locale.h>
#include <MobilePrefsKit.h>
#include <StringItem.h>

#include <algorithm>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "TrackerSettingsWindow"


using namespace BMobileKit;
using namespace BPrivate::MobilePrefs;


static const uint32 kMsgMobileBack = 'mBak';
static const uint32 kMsgMobilePage = 'mPag';
static const uint32 kMsgMobileControl = 'mCtl';
static const uint32 kMsgMobileRefresh = 'mRfs';
static const uint32 kMsgMobileRebuild = 'mRbd';


void
TrackerSettingsWindow::_SetMobileView(bool mobile)
{
	if (mobile == fPresentation->IsMobile())
		return;

	if (mobile) {
		// a phone opens on the list, a tablet on the page chosen on the
		// desktop
		fMobilePage = -1;
		_RebuildMobile();
	} else {
		fMobileNavigation = NULL;
		fMobileList = NULL;
		fMobileDetail = NULL;
		fMirror->Clear();
		fPresentation->Leave(this);
		if (fMobilePage >= 0)
			fSettingsTypeListView->Select(fMobilePage);
	}
}


void
TrackerSettingsWindow::FrameResized(float width, float height)
{
	_inherited::FrameResized(width, height);
	if (fPresentation->NeedsRebuild(this))
		PostMessage(kMsgMobileRebuild);
}


void
TrackerSettingsWindow::_RebuildMobile()
{
	fMobileNavigation = NULL;
	fMobileList = NULL;
	fMobileDetail = NULL;
	fMirror->Clear();
	bool phone = IsPhone(this);
	int32 page = fMobilePage;
	if (!phone && page < 0)
		page = std::max((int32)0, fSettingsTypeListView->CurrentSelection());
	fMobilePage = phone ? -1 : page;
	fPresentation->Enter(this, _BuildMobileView());
	if (phone && page >= 0)
		_ShowMobilePage(page);
	_UpdateMobile();
}


BView*
TrackerSettingsWindow::_BuildMobileView()
{
	bool phone = IsPhone(this);
	MobilePrefs::SettingsPage* listPage
		= new MobilePrefs::SettingsPage("pages", Title());
	fMobileList = listPage->SetTable();

	if (phone) {
		fMobileNavigation = new NavigationView("mobile");
		fMobileNavigation->Push(listPage);
		return fMobileNavigation;
	}

	fMobileNavigation = NULL;
	return MakeSplit(listPage, _BuildMobilePage(fMobilePage, false),
		Bounds().Width());
}


// The page with the controls of settings page `index`.
BView*
TrackerSettingsWindow::_BuildMobilePage(int32 index, bool phone)
{
	BStringItem* item = dynamic_cast<BStringItem*>(
		fSettingsTypeListView->ItemAt(index));
	MobilePrefs::SettingsPage* page = new MobilePrefs::SettingsPage("page",
		item != NULL ? item->Text() : "",
		phone ? B_TRANSLATE_SYSTEM_NAME("Tracker") : NULL,
		phone ? new BMessage(kMsgMobileBack) : NULL);
	fMobileDetail = page->SetTable();

	// The settings view must be attached (in the hidden desktop box) for
	// its controls to reach it.
	if (item != NULL && fSettingsTypeListView->CurrentSelection() != index) {
		fSettingsTypeListView->Select(index);
		_HandleChangedSettingsView();
	}
	return page;
}


void
TrackerSettingsWindow::_ShowMobilePage(int32 index)
{
	if (fMobileNavigation != NULL) {
		while (fMobileNavigation->Back())
			;
		fMobileDetail = NULL;
		fMirror->Clear();
		fMobilePage = index;
		if (index >= 0)
			fMobileNavigation->Push(_BuildMobilePage(index, true));
		_UpdateMobile();
		return;
	}

	// A tablet is built again for each page: pages put into a card view
	// beside an attached list are not laid out by the layout system.
	float top = fMobileList != NULL ? fMobileList->Bounds().top : 0;
	fMobilePage = index;
	_RebuildMobile();
	if (fMobileList != NULL && top > 0) {
		UpdateIfNeeded();
		fMobileList->ScrollTo(0, top);
	}
}


void
TrackerSettingsWindow::_UpdateMobile()
{
	if (!fPresentation->IsMobile())
		return;

	bool phone = fMobileNavigation != NULL;
	if (fMobileList != NULL) {
		TableRefill refill(fMobileList);
		AddHeader(fMobileList, B_TRANSLATE("Settings"));
		int32 selected = -1;
		for (int32 i = 0; i < fSettingsTypeListView->CountItems(); i++) {
			BStringItem* item = dynamic_cast<BStringItem*>(
				fSettingsTypeListView->ItemAt(i));
			SettingsView* view = _ViewAt(i);
			if (item == NULL || view == NULL)
				continue;
			BMessage* message = new BMessage(kMsgMobilePage);
			message->AddInt32("page", i);
			AddRow(fMobileList, item->Text(), NULL, message,
				phone ? B_ROW_CHEVRON : B_ROW_NO_ACCESSORY);
			if (i == fMobilePage)
				selected = fMobileList->CountItems() - 1;
		}

		if (fDefaultsButton->IsEnabled() || fRevertButton->IsEnabled())
			AddHeader(fMobileList, "");
		if (fDefaultsButton->IsEnabled()) {
			AddRow(fMobileList, fDefaultsButton->Label(), NULL,
				new BMessage(*fDefaultsButton->Message()));
		}
		if (fRevertButton->IsEnabled()) {
			AddRow(fMobileList, fRevertButton->Label(), NULL,
				new BMessage(*fRevertButton->Message()));
		}

		if (!phone && selected >= 0)
			HighlightRow(fMobileList, selected);
	}

	if (fMobileDetail != NULL && fMobilePage >= 0) {
		TableRefill refill(fMobileDetail);
		SettingsView* view = _ViewAt(fMobilePage);
		if (view != NULL)
			fMirror->Fill(fMobileDetail, view, kMsgMobileControl, this);
		fMobileDetail->SetEmptyText(B_TRANSLATE("No settings"));
	}
}


bool
TrackerSettingsWindow::_HandleMobileMessage(BMessage* message)
{
	switch (message->what) {
		case BMobileKit::B_MOBILE_WINDOW_QUERY:
		{
			// The window has its own touch layout although Tracker has
			// none: it is adopted like the file panel.
			BMessage reply(B_REPLY);
			reply.AddBool("file panel", true);
			message->SendReply(&reply);
			return true;
		}

		case BMobileKit::B_MOBILE_VIEW_CHANGED:
			_SetMobileView(message->GetBool("mobile", false));
			return true;

		case kMsgMobileRebuild:
			if (fPresentation->NeedsRebuild(this))
				_RebuildMobile();
			return true;

		case kMsgMobileBack:
			if (fMobileNavigation != NULL && fMobileNavigation->Back()) {
				fMobileDetail = NULL;
				fMirror->Clear();
				fMobilePage = -1;
			}
			return true;

		case kMsgMobilePage:
			_ShowMobilePage(message->GetInt32("page", -1));
			return true;

		case kMsgMobileControl:
			if (fMirror->Activate(message))
				PostMessage(kMsgMobileRefresh);
			return true;

		case kMsgMobileRefresh:
			_UpdateMobile();
			return true;
	}
	return false;
}
