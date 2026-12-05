/*
 * Copyright 2026, air/OS. Distributed under the MIT License.
 *
 * The touch presentation of the Application types window under air/OS
 * Mobile. Phone: the known applications; a tap pushes the application's
 * page: name, signature, path, version and description, Launch, Show in
 * Tracker and Edit. Tablet: the list beside the chosen application. The
 * rows select the application in the desktop list, whose controls hold the
 * information, and send the desktop buttons' messages.
 */


#include "ApplicationTypesWindow.h"

#include <Button.h>
#include <Catalog.h>
#include <TextView.h>

#include "MimeTypeListView.h"
#include "StringView.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Application Types Window"


using namespace BMobileKit;
using namespace BMobileKit::Settings;


static const uint32 kMsgMobileApp = 'mApp';
static const uint32 kMsgMobileBack = 'mBak';
static const uint32 kMsgMobileRebuild = 'mRbd';
static const uint32 kMsgMobileButton = 'mBtn';
static const uint32 kMsgMobileRemoveUninstalled = 'mRun';


void
ApplicationTypesWindow::_SetMobileView(bool mobile)
{
	if (mobile == fPresentation.IsMobile())
		return;

	if (mobile) {
		fMobileSignature = fCurrentType.Type() != NULL
			? fCurrentType.Type() : "";
		_RebuildMobile();
	} else {
		fMobileNavigation = NULL;
		fMobileList = NULL;
		fMobileApp = NULL;
		fPresentation.Leave();
		if (!fMobileSignature.IsEmpty())
			fTypeListView->SelectType(fMobileSignature);
	}
}


void
ApplicationTypesWindow::FrameResized(float width, float height)
{
	BWindow::FrameResized(width, height);
	if (fPresentation.NeedsRebuild(this))
		PostMessage(kMsgMobileRebuild);
}


void
ApplicationTypesWindow::_SelectMobileApp()
{
	if (!fMobileSignature.IsEmpty()
		&& (fCurrentType.Type() == NULL
			|| fMobileSignature.ICompare(fCurrentType.Type()) != 0)) {
		fTypeListView->SelectType(fMobileSignature);
		BMimeType type(fMobileSignature);
		_SetType(&type);
	}
}


void
ApplicationTypesWindow::_RebuildMobile()
{
	float top = fMobileList != NULL ? fMobileList->Bounds().top : 0;
	fMobileNavigation = NULL;
	fMobileList = NULL;
	fMobileApp = NULL;

	_SelectMobileApp();

	bool phone = IsPhone(this);
	BView* root;
	if (phone) {
		fMobileNavigation = new NavigationView("mobile");
		fMobileNavigation->Push(_BuildMobileList(true));
		if (!fMobileSignature.IsEmpty())
			fMobileNavigation->Push(_BuildMobileApp(true));
		root = fMobileNavigation;
	} else {
		root = new SplitView("split", _BuildMobileList(false), _BuildMobileApp(false));
	}

	fPresentation.EnterOwned(this, root);
	_UpdateMobile();
	if (fMobileList != NULL && top > 0) {
		UpdateIfNeeded();
		fMobileList->ScrollTo(0, top);
	}
}


BView*
ApplicationTypesWindow::_BuildMobileList(bool phone)
{
	SettingsPage* page = new SettingsPage("applications", Title());
	fMobileList = page->SetTable();
	return page;
}


BView*
ApplicationTypesWindow::_BuildMobileApp(bool phone)
{
	MimeTypeItem* item = fMobileSignature.IsEmpty()
		? NULL : fTypeListView->FindItem(fMobileSignature);
	SettingsPage* page = new SettingsPage("application",
		item != NULL ? item->Text() : B_TRANSLATE("Application"),
		phone ? Title() : NULL,
		phone ? new BMessage(kMsgMobileBack) : NULL);
	fMobileApp = page->SetTable();
	fMobileApp->SetEmptyText(B_TRANSLATE("No application selected"));
	return page;
}


void
ApplicationTypesWindow::_UpdateMobile()
{
	if (!fPresentation.IsMobile())
		return;

	bool phone = fMobileNavigation != NULL;

	if (fMobileList != NULL) {
		TableRefill refill(fMobileList);
		AddHeader(fMobileList, B_TRANSLATE("Applications"));
		for (int32 i = 0; i < fTypeListView->FullListCountItems(); i++) {
			MimeTypeItem* item = dynamic_cast<MimeTypeItem*>(
				fTypeListView->FullListItemAt(i));
			if (item == NULL)
				continue;
			BMessage* message = new BMessage(kMsgMobileApp);
			message->AddString("signature", item->Type());
			AddRow(fMobileList, item->Text(), item->Type(), message,
				phone ? B_ROW_CHEVRON : B_ROW_NO_ACCESSORY);
			if (!phone && fMobileSignature.ICompare(item->Type()) == 0)
				HighlightRow(fMobileList, fMobileList->CountItems() - 1);
		}
		AddHeader(fMobileList, "");
		TableRow* row = AddRow(fMobileList, fRemoveTypeButton->Label(), NULL,
			new BMessage(kMsgMobileRemoveUninstalled));
		row->SetDestructive(true);
	}

	if (fMobileApp == NULL)
		return;

	TableRefill refill(fMobileApp);
	if (fMobileSignature.IsEmpty() || fCurrentType.Type() == NULL
		|| fMobileSignature.ICompare(fCurrentType.Type()) != 0)
		return;
	TableView* table = fMobileApp;

	AddHeader(table, B_TRANSLATE("Information"));
	AddRow(table, RowTitle(fNameView->Label()), fNameView->Text(), NULL);
	AddRow(table, RowTitle(fSignatureView->Label()), fSignatureView->Text(),
		NULL);
	if (fPathView->Text() != NULL && fPathView->Text()[0] != '\0')
		AddRow(table, RowTitle(fPathView->Label()), fPathView->Text(), NULL);

	if (fVersionView->Text() != NULL && fVersionView->Text()[0] != '\0') {
		AddHeader(table, B_TRANSLATE("Version"));
		AddRow(table, RowTitle(fVersionView->Label()), fVersionView->Text(),
			NULL);
		if (fDescriptionView->Text()[0] != '\0') {
			AddRow(table, RowTitle(fDescriptionLabel->Label()),
				fDescriptionView->Text(), NULL);
		}
	}

	AddHeader(table, "");
	BButton* buttons[] = { fLaunchButton, fTrackerButton, fEditButton };
	for (int32 i = 0; i < 3; i++) {
		if (!buttons[i]->IsEnabled())
			continue;
		BMessage* message = new BMessage(kMsgMobileButton);
		message->AddInt32("button", i);
		AddRow(table, RowTitle(buttons[i]->Label()), NULL, message);
	}
}


bool
ApplicationTypesWindow::_HandleMobileMessage(BMessage* message)
{
	switch (message->what) {
		case BMobileKit::B_MOBILE_VIEW_CHANGED:
			_SetMobileView(message->GetBool("mobile", false));
			return true;

		case kMsgMobileRebuild:
			if (fPresentation.NeedsRebuild(this))
				_RebuildMobile();
			return true;

		case kMsgMobileBack:
			if (fMobileNavigation != NULL && fMobileNavigation->Back()) {
				fMobileSignature = "";
				fMobileApp = NULL;
			}
			return true;

		case kMsgMobileApp:
			if (!fPresentation.IsMobile())
				return true;
			fMobileSignature = message->GetString("signature", "");
			_SelectMobileApp();
			if (SplitView* split = fPresentation.TabletSplit())
				split->SetDetail(_BuildMobileApp(false));
			else {
				fMobileNavigation->Back();
				fMobileNavigation->Push(_BuildMobileApp(true));
			}
			_UpdateMobile();
			return true;

		case kMsgMobileButton:
		{
			BButton* buttons[] = { fLaunchButton, fTrackerButton, fEditButton };
			int32 index = message->GetInt32("button", -1);
			if (index >= 0 && index < 3 && buttons[index]->IsEnabled())
				buttons[index]->Invoke();
			return true;
		}

		case kMsgMobileRemoveUninstalled:
		{
			ActionSheet* sheet = new ActionSheet(this,
				B_TRANSLATE("Removing uninstalled application types"));
			sheet->AddAction(fRemoveTypeButton->Label(),
				*fRemoveTypeButton->Message(), B_ACTION_DESTRUCTIVE);
			sheet->Open();
			return true;
		}
	}
	return false;
}
