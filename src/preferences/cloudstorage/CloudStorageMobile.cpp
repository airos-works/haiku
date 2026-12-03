/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


/*!	The touch presentation of the Cloud Storage preferences: the accounts
	with their state, Add account (the sign-in window, which fills the
	screen under the shell), the sync settings for all accounts as switches
	and pickers, and a page per account with its state, storage, folder,
	sync mode and actions. The server's state and the desktop's views stay
	the model: an account's page shows what the desktop's account view
	shows for it and sends the same requests.
*/


#include "CloudStorageWindow.h"

#include <Button.h>
#include <CardLayout.h>
#include <Catalog.h>
#include <CheckBox.h>
#include <MenuItem.h>
#include <PopUpMenu.h>
#include <StatusBar.h>
#include <StringView.h>
#include <TextControl.h>
#include <TextView.h>

#include <CloudStorage.h>

#include "AccountListView.h"
#include "AccountView.h"
#include "Messages.h"
#include "Providers.h"
#include "Utilities.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "CloudStorageMobile"


namespace mk = BMobileKit;


static const uint32 kPageRoot = 'csRt';
static const uint32 kPageAccount = 'csAc';
static const uint32 kPageName = 'csNm';

static const uint32 kMsgMobileAccount = 'csma';
static const uint32 kMsgMobileCheck = 'csmc';
static const uint32 kMsgMobileMenu = 'csmm';
static const uint32 kMsgMobileName = 'csmn';
static const uint32 kMsgMobileMode = 'csmo';
static const uint32 kMsgMobileSaveName = 'csms';
static const uint32 kMsgMobileRemove = 'csmr';

// The account view's requests (AccountView.cpp)
static const uint32 kMsgMode = 'vmod';
static const uint32 kMsgSyncNow = 'vsyn';
static const uint32 kMsgPause = 'vpau';
static const uint32 kMsgProblemAction = 'vpac';

// Its notice cards
enum {
	kNoticeNone = 0,
	kNoticeProgress = 1,
	kNoticeProblem = 2
};


static BMessage
AccountKey(uint32 what, const char* id)
{
	BMessage key(what);
	key.AddString("id", id);
	return key;
}


// #pragma mark - CloudRootPage


class CloudRootPage : public MobilePage {
public:
	CloudRootPage(CloudStorageWindow* window)
		:
		MobilePage(B_TRANSLATE_SYSTEM_NAME("Cloud Storage"),
			BMessage(kPageRoot)),
		fWindow(window)
	{
		fTable = AddTable();
	}

	virtual void Refresh()
	{
		CloudStorageWindow* w = fWindow;
		MobileTableFiller fill(fTable);
		int32 engine = w->fState.GetInt32("engine", kCloudEngineReady);
		bool usable = w->fConnected && engine == kCloudEngineReady;
		bool broken = engine == kCloudEngineMissing
			|| engine == kCloudEngineFailed;

		fill.Header(B_TRANSLATE("Accounts"));
		int32 count = 0;
		BMessage account;
		for (int32 i = 0; w->fState.FindMessage("account", i, &account)
				== B_OK; i++) {
			if (account.GetInt32("state", 0) == kCloudStateSigningIn
				&& account.GetBool("new", false)) {
				continue;
			}
			BMessage* message = new BMessage(kMsgMobileAccount);
			message->AddString("id", account.GetString("id", ""));
			MobileValueRow* row = fill.Value(account.GetString("name", ""),
				AccountStatusText(account).String(), message,
				mk::B_ROW_CHEVRON);
			const BBitmap* icon = ProviderIconFor(
				account.GetString("provider", ""));
			if (icon != NULL)
				row->SetIcon(icon);
			count++;
		}
		if (count == 0 || !usable) {
			// What the desktop's empty pane says
			BString text(w->fEmptyTitle->Text());
			if (w->fEmptyText->TextLength() > 0)
				text << "\n" << w->fEmptyText->Text();
			if (engine == kCloudEngineStarting && w->fConnected)
				text = B_TRANSLATE("Cloud Storage is starting" B_UTF8_ELLIPSIS);
			fill.Note(text.String(), w->fConnected && broken);
		}
		if (usable) {
			fill.Row(B_TRANSLATE("Add account" B_UTF8_ELLIPSIS), NULL,
				new BMessage(kMsgAddAccount))->SetGlyph(mk::B_GLYPH_ADD);
		}

		if (!w->fConnected)
			return;

		fill.Header(B_TRANSLATE("Sync settings for all accounts"));
		_Check(fill, w->fWatch, "watch");
		_Check(fill, w->fAutostart, "autostart");
		_Check(fill, w->fNotify, "notify");
		_Menu(fill, B_TRANSLATE("Check for changes"), w->fIntervalMenu);
		_Menu(fill, B_TRANSLATE("Upload limit"), w->fUploadMenu);
		_Menu(fill, B_TRANSLATE("Download limit"), w->fDownloadMenu);
	}

	virtual void MessageReceived(BMessage* message)
	{
		CloudStorageWindow* w = fWindow;
		switch (message->what) {
			case kMsgMobileAccount:
				if (Settings() != NULL) {
					Settings()->Push(AccountKey(kPageAccount,
						message->GetString("id", "")), this);
				}
				break;

			case kMsgAddAccount:
				w->PostMessage(message);
				break;

			case kMsgMobileCheck:
			{
				// The desktop's check box, then its message
				BCheckBox* box = dynamic_cast<BCheckBox*>(
					w->FindView(message->GetString("check", "")));
				if (box == NULL)
					break;
				box->SetValue(box->Value() == B_CONTROL_ON
					? B_CONTROL_OFF : B_CONTROL_ON);
				box->Invoke();
				Refresh();
				break;
			}

			case kMsgMobileMenu:
			{
				BPopUpMenu* menu;
				if (message->FindPointer("menu", (void**)&menu) != B_OK)
					break;
				mk::ActionSheet* sheet = new mk::ActionSheet(w,
					message->GetString("title", ""));
				for (int32 i = 0; i < menu->CountItems(); i++) {
					BMenuItem* item = menu->ItemAt(i);
					if (item->Message() != NULL)
						sheet->AddAction(item->Label(), *item->Message());
				}
				sheet->Open();
				break;
			}

			default:
				MobilePage::MessageReceived(message);
		}
	}

private:
	void _Check(MobileTableFiller& fill, BCheckBox* box, const char* name)
	{
		BMessage* message = new BMessage(kMsgMobileCheck);
		message->AddString("check", name);
		fill.Switch(box->Label(), box->Value() == B_CONTROL_ON, message);
	}

	void _Menu(MobileTableFiller& fill, const char* title, BPopUpMenu* menu)
	{
		BMessage* message = new BMessage(kMsgMobileMenu);
		message->AddPointer("menu", menu);
		message->AddString("title", title);
		BMenuItem* marked = menu->FindMarked();
		fill.Value(title, marked != NULL ? marked->Label() : "", message,
			mk::B_ROW_CHEVRON);
	}

	CloudStorageWindow*	fWindow;
	mk::TableView*		fTable;
};


// #pragma mark - CloudAccountPage


/*!	The account is the one selected in the desktop's list, so the desktop's
	account view holds what it says about it (progress, a problem and what
	to do about it); the page shows that and sends the view's requests.
*/
class CloudAccountPage : public MobilePage {
public:
	CloudAccountPage(CloudStorageWindow* window, const BMessage& key)
		:
		MobilePage("", key),
		fWindow(window),
		fID(key.GetString("id", ""))
	{
		fTable = AddTable();
	}

	virtual void Refresh()
	{
		CloudStorageWindow* w = fWindow;
		BMessage account;
		if (!w->_FindAccount(fID, account))
			return;
		AccountView* view = w->fAccountView;
		if (strcmp(view->ID(), fID.String()) != 0)
			w->_ShowAccount(fID);
		SetTitle(account.GetString("name", ""));

		MobileTableFiller fill(fTable);
		int32 state = account.GetInt32("state", kCloudStateIdle);
		bool paused = account.GetBool("paused", false);

		fill.Header("");
		fill.Value(B_TRANSLATE("Name"), account.GetString("name", ""),
			new BMessage(kMsgMobileName), mk::B_ROW_CHEVRON);
		const cloud_provider* provider
			= FindCloudProvider(account.GetString("provider", ""));
		if (provider != NULL)
			fill.Value(B_TRANSLATE("Service"), provider->name);
		fill.Value(B_TRANSLATE("Status"),
			AccountStatusText(account).String());
		fill.Value(B_TRANSLATE("Storage"), UsageText(account).String());
		fill.Value(B_TRANSLATE("Last sync"), LastSyncText(account).String());

		int32 notice = view->fNotice->VisibleIndex();
		if (notice == kNoticeProgress) {
			BString text(view->fProgress->Text());
			if (view->fProgress->TrailingText()[0] != '\0')
				text << " · " << view->fProgress->TrailingText();
			if (view->fCurrent->Text()[0] != '\0')
				text << "\n" << view->fCurrent->Text();
			fill.Header(B_TRANSLATE("Syncing"));
			fill.Note(text.String());
		} else if (notice == kNoticeProblem) {
			fill.Header("");
			fill.Note(view->fProblem->Text(), state != kCloudStateSetup);
			fill.Action(view->fProblemAction->Label(),
				new BMessage(kMsgProblemAction));
		}

		fill.Header(B_TRANSLATE("Folder on this computer"));
		fill.Value(B_TRANSLATE("Folder"), account.GetString("folder", ""));
		fill.Row(B_TRANSLATE("Change folder" B_UTF8_ELLIPSIS), NULL,
			new BMessage(kMsgChangeFolder), mk::B_ROW_CHEVRON);

		fill.Header(B_TRANSLATE("Sync"));
		BMenuItem* mode = view->fModeMenu->FindMarked();
		fill.Value(B_TRANSLATE("Direction"),
			mode != NULL ? mode->Label() : "", new BMessage(kMsgMobileMode),
			mk::B_ROW_CHEVRON);
		if (view->fModeHelp->Text()[0] != '\0')
			fill.Note(view->fModeHelp->Text());
		if (view->fSyncNow->IsEnabled()) {
			fill.Action(B_TRANSLATE("Sync now"),
				new BMessage(kMsgSyncNow));
		}
		if (view->fPause->IsEnabled()) {
			fill.Action(paused ? B_TRANSLATE("Resume syncing")
				: B_TRANSLATE("Pause syncing"), new BMessage(kMsgPause));
		}

		fill.Header("");
		if (state != kCloudStateSigningIn) {
			BMessage* signIn = new BMessage(kMsgSignInAgain);
			signIn->AddString("id", fID);
			fill.Row(B_TRANSLATE("Sign in again" B_UTF8_ELLIPSIS), NULL,
				signIn);
		}
		fill.Action(B_TRANSLATE("Remove account"),
			new BMessage(kMsgMobileRemove), true);
		fill.Note(B_TRANSLATE("Which folders of the account sync and what "
			"its syncs did are on the desktop's Folders and Activity tabs."));
	}

	virtual void MessageReceived(BMessage* message)
	{
		CloudStorageWindow* w = fWindow;
		AccountView* view = w->fAccountView;
		switch (message->what) {
			case kMsgMobileName:
				if (Settings() != NULL)
					Settings()->Push(AccountKey(kPageName, fID), this);
				break;

			case kMsgMobileMode:
			{
				mk::ActionSheet* sheet = new mk::ActionSheet(w,
					B_TRANSLATE("Direction"));
				for (int32 i = 0; i < view->fModeMenu->CountItems(); i++) {
					BMenuItem* item = view->fModeMenu->ItemAt(i);
					if (item->Message() == NULL)
						continue;
					BMessage choice(*item->Message());
					choice.AddString("mobile:id", fID);
					sheet->AddAction(item->Label(), choice);
				}
				sheet->Open();
				break;
			}

			case kMsgSyncNow:
			case kMsgPause:
			case kMsgProblemAction:
				// The desktop's view shows this account (Refresh selects it)
				if (strcmp(view->ID(), fID.String()) == 0)
					w->PostMessage(message, view);
				break;

			case kMsgChangeFolder:
			case kMsgSignInAgain:
				w->PostMessage(message);
				break;

			case kMsgMobileRemove:
			{
				BMessage account;
				if (!w->_FindAccount(fID, account))
					break;
				BString title;
				title.SetToFormat(B_TRANSLATE("Remove the account \"%s\"? "
					"Its folder %s and the files in it stay on this "
					"computer, and nothing is deleted in the cloud."),
					account.GetString("name", ""),
					account.GetString("folder", ""));
				mk::ActionSheet* sheet = new mk::ActionSheet(w, title);
				// The desktop's alert answers with the second button
				BMessage confirmed(kMsgRemoveConfirmed);
				confirmed.AddString("id", fID);
				confirmed.AddInt32("which", 1);
				sheet->AddAction(B_TRANSLATE("Remove account"), confirmed,
					mk::B_ACTION_DESTRUCTIVE);
				sheet->Open();
				break;
			}

			default:
				MobilePage::MessageReceived(message);
		}
	}

private:
	CloudStorageWindow*	fWindow;
	BString				fID;
	mk::TableView*		fTable;
};


// #pragma mark - CloudNamePage


class CloudNamePage : public MobilePage {
public:
	CloudNamePage(CloudStorageWindow* window, const BMessage& key)
		:
		MobilePage(B_TRANSLATE("Name"), key),
		fWindow(window),
		fID(key.GetString("id", ""))
	{
		fSave = new mk::MetalButton("save", B_TRANSLATE("Save"),
			new BMessage(kMsgMobileSaveName));
		SetRightView(fSave);
		MobileFormView* form = AddForm();
		BMessage account;
		window->_FindAccount(fID, account);
		fName = form->AddControl(new BTextControl("name", NULL,
			account.GetString("name", ""), new BMessage(kMsgMobileSaveName)));
		form->AddText(B_TRANSLATE("The account's name in the list and in "
			"notifications."));
		form->AddGlue();
	}

	virtual void AttachedToWindow()
	{
		MobilePage::AttachedToWindow();
		fSave->SetTarget(this);
		fName->SetTarget(this);
		fName->MakeFocus(true);
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgMobileSaveName:
			{
				BString name(fName->Text());
				name.Trim();
				BMessage account;
				if (!name.IsEmpty() && fWindow->_FindAccount(fID, account)
					&& name != account.GetString("name", "")) {
					BMessage request(kCloudSetAccount);
					request.AddString("id", fID);
					request.AddString("name", name);
					BString text;
					if (CloudRequest(request, NULL, &text) != B_OK)
						fWindow->_Alert(text);
				}
				if (Settings() != NULL)
					Looper()->PostMessage(kMsgMobilePageBack, this);
				break;
			}

			default:
				MobilePage::MessageReceived(message);
		}
	}

private:
	CloudStorageWindow*	fWindow;
	BString				fID;
	BTextControl*		fName;
	mk::MetalButton*	fSave;
};


// #pragma mark - CloudStorageWindow


void
CloudStorageWindow::SetMobileView(bool mobile)
{
	fMobile->Set(mobile, [this]() {
		fMobileView = new MobileSettingsView(BMessage(kPageRoot),
			[this](const BMessage& key) { return _MakeMobilePage(key); });
		return fMobileView;
	});
	_RefreshMobile();
}


MobilePage*
CloudStorageWindow::_MakeMobilePage(const BMessage& key)
{
	if (key.what == kPageRoot)
		return new CloudRootPage(this);

	BMessage account;
	if (!_FindAccount(key.GetString("id", NULL), account))
		return NULL;
	switch (key.what) {
		case kPageAccount:
			_ShowAccount(key.GetString("id", ""));
			return new CloudAccountPage(this, key);
		case kPageName:
			return new CloudNamePage(this, key);
	}
	return NULL;
}


bool
CloudStorageWindow::_MobileMessageReceived(BMessage* message)
{
	switch (message->what) {
		case BMobileKit::B_MOBILE_VIEW_CHANGED:
			SetMobileView(message->GetBool("mobile", false));
			return true;

		case kMsgMode:
		{
			// A direction picked on an account's page: for the account
			// view, which shows that account
			const char* id = message->GetString("mobile:id", NULL);
			if (id == NULL)
				return false;
			_ShowAccount(id);
			PostMessage(message, fAccountView);
			return true;
		}
	}
	return false;
}


void
CloudStorageWindow::_RefreshMobile()
{
	if (fMobile == NULL || fMobileView == NULL || !fMobile->IsMobile())
		return;
	// A tablet shows the first account next to the list
	BMessage first;
	BMessage account;
	for (int32 i = 0; fState.FindMessage("account", i, &account) == B_OK;
			i++) {
		if (account.GetInt32("state", 0) == kCloudStateSigningIn
			&& account.GetBool("new", false)) {
			continue;
		}
		first = AccountKey(kPageAccount, account.GetString("id", ""));
		break;
	}
	fMobileView->SetDefaultDetail(first);
	fMobileView->Refresh();
}


void
CloudStorageWindow::_MobileStateChanged()
{
	if (fMobileView == NULL)
		return;
	// Close the pages of accounts that are gone
	fMobileView->PopWhile([this](const BMessage& key) {
		BMessage account;
		return key.what != kPageRoot
			&& !_FindAccount(key.GetString("id", NULL), account);
	});
	_RefreshMobile();
}


/*!	Selects the account in the desktop's list, so its account view (and
	the requests that go through it) are that account's.
*/
void
CloudStorageWindow::_ShowAccount(const char* id)
{
	const char* selected = fList->SelectedID();
	if (selected != NULL && strcmp(selected, id) == 0)
		return;
	fList->SelectID(id);
	_UpdateSelection();
}
