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

#include <Alert.h>
#include <Button.h>
#include <CardLayout.h>
#include <Catalog.h>
#include <CheckBox.h>
#include <MenuField.h>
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
#include "SettingsSyncView.h"
#include "Utilities.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "CloudStorageMobile"


namespace mk = BMobileKit;


static const uint32 kPageRoot = 'csRt';
static const uint32 kPageAccount = 'csAc';
static const uint32 kPageName = 'csNm';
static const uint32 kPageSync = 'csSy';
static const uint32 kPageSyncOn = 'csSo';
static const uint32 kPageDeviceName = 'csDn';

static const uint32 kMsgMobileAccount = 'csma';
static const uint32 kMsgMobileCheck = 'csmc';
static const uint32 kMsgMobileMenu = 'csmm';
static const uint32 kMsgMobileName = 'csmn';
static const uint32 kMsgMobileMode = 'csmo';
static const uint32 kMsgMobileSaveName = 'csms';
static const uint32 kMsgMobileRemove = 'csmr';
static const uint32 kMsgMobileSync = 'csys';
static const uint32 kMsgMobileSyncItem = 'csyi';
static const uint32 kMsgMobileSyncApply = 'csya';
static const uint32 kMsgMobileSyncNow = 'csyn';
static const uint32 kMsgMobileSyncOff = 'csyo';
static const uint32 kMsgMobileSyncOffConfirmed = 'csyc';
static const uint32 kMsgMobileSyncTurnOn = 'csyt';
static const uint32 kMsgMobileSyncOnPage = 'csyp';
static const uint32 kMsgMobileSyncAccount = 'csyA';
static const uint32 kMsgMobileSyncEdit = 'csyE';
static const uint32 kMsgMobileDeviceName = 'csdn';
static const uint32 kMsgMobileSaveDevice = 'csds';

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


class CloudRootPage : public BMobileKit::Settings::ModelPage {
public:
	CloudRootPage(CloudStorageWindow* window)
		:
		BMobileKit::Settings::ModelPage(B_TRANSLATE_SYSTEM_NAME("Cloud Storage"),
			BMessage(kPageRoot)),
		fWindow(window)
	{
		fTable = AddTable();
	}

	virtual void Refresh()
	{
		CloudStorageWindow* w = fWindow;
		BMobileKit::Settings::TableRefill fill(fTable);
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
			BMobileKit::TableRow* row = fill.Value(account.GetString("name", ""),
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

		if (usable && count > 0) {
			BMessage sync;
			w->fState.FindMessage("settings_sync", &sync);
			fill.Header("");
			fill.Value(B_TRANSLATE("Settings Sync"),
				sync.GetBool("enabled", false) ? B_TRANSLATE("On")
					: B_TRANSLATE("Off"), new BMessage(kMsgMobileSync),
				mk::B_ROW_CHEVRON);
		}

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

			case kMsgMobileSync:
				if (Settings() != NULL)
					Settings()->Push(BMessage(kPageSync), this);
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
				BMobileKit::Settings::ModelPage::MessageReceived(message);
		}
	}

private:
	void _Check(BMobileKit::Settings::TableRefill& fill, BCheckBox* box, const char* name)
	{
		BMessage* message = new BMessage(kMsgMobileCheck);
		message->AddString("check", name);
		fill.Switch(box->Label(), box->Value() == B_CONTROL_ON, message);
	}

	void _Menu(BMobileKit::Settings::TableRefill& fill, const char* title, BPopUpMenu* menu)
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
class CloudAccountPage : public BMobileKit::Settings::ModelPage {
public:
	CloudAccountPage(CloudStorageWindow* window, const BMessage& key)
		:
		BMobileKit::Settings::ModelPage("", key),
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

		BMobileKit::Settings::TableRefill fill(fTable);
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
				BMobileKit::Settings::ModelPage::MessageReceived(message);
		}
	}

private:
	CloudStorageWindow*	fWindow;
	BString				fID;
	mk::TableView*		fTable;
};


// #pragma mark - CloudNamePage


class CloudNamePage : public BMobileKit::Settings::ModelPage {
public:
	CloudNamePage(CloudStorageWindow* window, const BMessage& key)
		:
		BMobileKit::Settings::ModelPage(B_TRANSLATE("Name"), key),
		fWindow(window),
		fID(key.GetString("id", ""))
	{
		fSave = new mk::MetalButton("save", B_TRANSLATE("Save"),
			new BMessage(kMsgMobileSaveName));
		SetRightView(fSave);
		BMobileKit::FormView* form = AddForm();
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
		BMobileKit::Settings::ModelPage::AttachedToWindow();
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
					Looper()->PostMessage(BMobileKit::Settings::kMsgMobilePageBack, this);
				break;
			}

			default:
				BMobileKit::Settings::ModelPage::MessageReceived(message);
		}
	}

private:
	CloudStorageWindow*	fWindow;
	BString				fID;
	BTextControl*		fName;
	mk::MetalButton*	fSave;
};


// #pragma mark - CloudSyncPage


/*!	Settings sync: how it is doing and which applications it syncs, or
	(when it is off) the way to turn it on.
*/
class CloudSyncPage : public BMobileKit::Settings::ModelPage {
public:
	CloudSyncPage(CloudStorageWindow* window)
		:
		BMobileKit::Settings::ModelPage(B_TRANSLATE("Settings Sync"), BMessage(kPageSync)),
		fWindow(window)
	{
		fTable = AddTable();
	}

	virtual void Refresh()
	{
		BMessage sync;
		fWindow->fState.FindMessage("settings_sync", &sync);
		BMobileKit::Settings::TableRefill fill(fTable);

		if (!sync.GetBool("enabled", false)) {
			fill.Header("");
			fill.Note(B_TRANSLATE("Keep your accounts and the settings of "
				"your applications the same on all your computers: set up a "
				"new computer by signing in to your cloud storage and "
				"turning this on. The settings are kept encrypted in a "
				"hidden folder of the account."));
			if (sync.GetInt32("state", 0) == kCloudSettingsOff
				&& sync.GetString("error", "")[0] != '\0') {
				fill.Note(sync.GetString("error", ""), true);
			}
			fill.Row(B_TRANSLATE("Turn on" B_UTF8_ELLIPSIS), NULL,
				new BMessage(kMsgMobileSyncOnPage), mk::B_ROW_CHEVRON);
			return;
		}

		fill.Header("");
		int32 state = sync.GetInt32("state", 0);
		fill.Value(B_TRANSLATE("Status"),
			SettingsSyncStatusText(sync).String());
		if (state == kCloudSettingsError)
			fill.Note(sync.GetString("error", ""), true);
		fill.Value(B_TRANSLATE("Kept in"), SettingsSyncAccountName(
			fWindow->fState, sync.GetString("account", "")).String());
		fill.Value(B_TRANSLATE("This computer"),
			sync.GetString("device_name", ""),
			new BMessage(kMsgMobileDeviceName), mk::B_ROW_CHEVRON);
		fill.Value(B_TRANSLATE("Computers"),
			SettingsSyncDevicesText(sync).String());
		if (state == kCloudSettingsIdle || state == kCloudSettingsError)
			fill.Action(B_TRANSLATE("Sync now"),
				new BMessage(kMsgMobileSyncNow));

		fill.Header(B_TRANSLATE("Applications"));
		BMessage item;
		for (int32 i = 0; sync.FindMessage("item", i, &item) == B_OK; i++) {
			BMessage* message = new BMessage(kMsgMobileSyncItem);
			message->AddString("item", item.GetString("id", ""));
			message->AddBool("enabled", !item.GetBool("enabled", true));
			BString status = SettingsItemStatusText(item);
			fill.Switch(item.GetString("name", ""),
				item.GetBool("enabled", true), message, status.String());
			if (item.GetInt32("state", 0) == kCloudItemWaiting) {
				BString label;
				label.SetToFormat(B_TRANSLATE("Apply %s settings now"),
					item.GetString("name", ""));
				message = new BMessage(kMsgMobileSyncApply);
				message->AddString("item", item.GetString("id", ""));
				fill.Action(label, message);
			}
		}

		fill.Header("");
		fill.Action(B_TRANSLATE("Turn off Settings Sync"),
			new BMessage(kMsgMobileSyncOff), true);
	}

	virtual void MessageReceived(BMessage* message)
	{
		CloudStorageWindow* w = fWindow;
		switch (message->what) {
			case kMsgMobileSyncOnPage:
				if (Settings() != NULL)
					Settings()->Push(BMessage(kPageSyncOn), this);
				break;

			case kMsgMobileDeviceName:
				if (Settings() != NULL)
					Settings()->Push(BMessage(kPageDeviceName), this);
				break;

			case kMsgMobileSyncNow:
			{
				BMessage request(kCloudSettingsSyncNow);
				_Send(request);
				break;
			}

			case kMsgMobileSyncItem:
			{
				BMessage request(kCloudSetSettingsSync);
				request.AddString("item", message->GetString("item", ""));
				request.AddBool("item_enabled",
					message->GetBool("enabled", true));
				_Send(request);
				break;
			}

			case kMsgMobileSyncApply:
			{
				BMessage request(kCloudSettingsSyncApply);
				request.AddString("item", message->GetString("item", ""));
				_Send(request);
				break;
			}

			case kMsgMobileSyncOff:
			{
				mk::ActionSheet* sheet = new mk::ActionSheet(w,
					B_TRANSLATE("Stop syncing settings on this computer? The "
						"settings stay as they are here and in the cloud, "
						"and other computers go on syncing them."));
				BMessage confirmed(kMsgMobileSyncOffConfirmed);
				sheet->AddAction(B_TRANSLATE("Turn off"), confirmed,
					mk::B_ACTION_DESTRUCTIVE);
				sheet->Open();
				break;
			}

			default:
				BMobileKit::Settings::ModelPage::MessageReceived(message);
		}
	}

private:
	// The reply goes to the window, which tells about failures.
	void _Send(BMessage& request)
	{
		CloudServer().SendMessage(&request, fWindow);
	}

	CloudStorageWindow*	fWindow;
	mk::TableView*		fTable;
};


// #pragma mark - CloudSyncOnPage


/*!	Turning settings sync on: the account, the passphrase and, when the
	account has settings of other computers already, which settings win.
*/
class CloudSyncOnPage : public BMobileKit::Settings::ModelPage {
public:
	CloudSyncOnPage(CloudStorageWindow* window)
		:
		BMobileKit::Settings::ModelPage(B_TRANSLATE("Turn on"), BMessage(kPageSyncOn)),
		fWindow(window),
		fProbedExists(false),
		fTurningOn(false)
	{
		fTurnOn = new mk::MetalButton("turn on", B_TRANSLATE("Turn on"),
			new BMessage(kMsgMobileSyncTurnOn));
		SetRightView(fTurnOn);

		BMobileKit::FormView* form = AddForm();
		form->AddHeading(B_TRANSLATE("Keep settings in"));
		fAccountMenu = new BPopUpMenu(B_TRANSLATE("Choose an account"));
		BMessage accounts;
		SettingsSyncAccounts(window->fState, accounts);
		BMessage account;
		for (int32 i = 0; accounts.FindMessage("account", i, &account)
				== B_OK; i++) {
			BMessage* message = new BMessage(kMsgMobileSyncAccount);
			message->AddString("id", account.GetString("id", ""));
			BMenuItem* item = new BMenuItem(account.GetString("name", ""),
				message);
			fAccountMenu->AddItem(item);
			if (i == 0)
				item->SetMarked(true);
		}
		fAccount = form->AddControl(new BMenuField("account", NULL,
			fAccountMenu));
		fFound = form->AddText("");
		form->AddHeading(B_TRANSLATE("Passphrase"));
		fPassphrase = form->AddControl(new BTextControl("passphrase", NULL,
			"", NULL));
		fPassphrase->TextView()->HideTyping(true);
		fPassphrase->SetModificationMessage(
			new BMessage(kMsgMobileSyncEdit));
		fRepeatHeading = form->AddHeading(B_TRANSLATE("Repeat"));
		fRepeat = form->AddControl(new BTextControl("repeat", NULL, "",
			NULL));
		fRepeat->TextView()->HideTyping(true);
		fRepeat->SetModificationMessage(new BMessage(kMsgMobileSyncEdit));
		form->AddSpace();
		fKeepLocal = form->AddSwitch(B_TRANSLATE("Keep this computer's settings where both have "
				"some"), NULL);
		form->AddGlue();
	}

	virtual void AttachedToWindow()
	{
		BMobileKit::Settings::ModelPage::AttachedToWindow();
		fTurnOn->SetTarget(this);
		fAccountMenu->SetTargetForItems(this);
		fPassphrase->SetTarget(this);
		fRepeat->SetTarget(this);
		_Probe();
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgMobileSyncAccount:
				_Probe();
				break;

			case kMsgMobileSyncEdit:
				_Update();
				break;

			case kMsgMobileSyncTurnOn:
			{
				BString account = _Account();
				BString passphrase(fPassphrase->Text());
				if (fTurningOn || account.IsEmpty() || fProbed != account
					|| passphrase.IsEmpty()) {
					break;
				}
				if (!fProbedExists && passphrase != fRepeat->Text()) {
					fWindow->_Alert(B_TRANSLATE("The two passphrases are not "
						"the same."));
					break;
				}
				BMessage request(kCloudSetSettingsSync);
				request.AddBool("enabled", true);
				request.AddString("account", account);
				request.AddString("passphrase", passphrase);
				request.AddInt32("prefer",
					fKeepLocal->Value() == B_CONTROL_ON
						? kCloudPreferLocal : kCloudPreferCloud);
				fTurningOn = true;
				CloudServer().SendMessage(&request, this);
				_Update();
				break;
			}

			case kCloudSettingsSyncProbe:
				if (fProbing != message->GetString("account", "")) {
					break;
				}
				if (message->GetInt32("error", B_ERROR) == B_OK) {
					fProbed = fProbing;
					fProbedExists = message->GetBool("exists", false);
				}
				fProbing = "";
				_Update();
				break;

			case kCloudSetSettingsSync:
			{
				fTurningOn = false;
				if (message->GetInt32("error", B_ERROR) != B_OK) {
					BString text(message->GetString("message", ""));
					if (text.IsEmpty())
						text = B_TRANSLATE("Settings Sync could not be "
							"turned on.");
					fWindow->_Alert(text);
					_Update();
					break;
				}
				if (Settings() != NULL)
					Looper()->PostMessage(BMobileKit::Settings::kMsgMobilePageBack, this);
				break;
			}

			default:
				BMobileKit::Settings::ModelPage::MessageReceived(message);
		}
	}

private:
	BString _Account() const
	{
		BMenuItem* item = fAccountMenu->FindMarked();
		return item != NULL ? item->Message()->GetString("id", "") : "";
	}

	void _Probe()
	{
		fProbed = "";
		fProbing = _Account();
		if (!fProbing.IsEmpty()) {
			BMessage request(kCloudSettingsSyncProbe);
			request.AddString("account", fProbing);
			CloudServer().SendMessage(&request, this);
		}
		_Update();
	}

	void _Update()
	{
		bool known = !fProbed.IsEmpty() && fProbed == _Account();
		bool existing = known && fProbedExists;
		if (_Account().IsEmpty()) {
			fFound->SetText(B_TRANSLATE("Add a cloud account first."));
		} else if (!fProbing.IsEmpty()) {
			fFound->SetText(B_TRANSLATE("Looking for settings"
				B_UTF8_ELLIPSIS));
		} else if (!known) {
			fFound->SetText(B_TRANSLATE("The account does not answer."));
		} else if (existing) {
			fFound->SetText(B_TRANSLATE("It has settings from another "
				"computer: use the passphrase you chose there."));
		} else {
			fFound->SetText(B_TRANSLATE("Choose a passphrase; it cannot be "
				"recovered."));
		}
		if (fRepeat->IsHidden(fRepeat) != existing) {
			if (existing) {
				fRepeatHeading->Hide();
				fRepeat->Hide();
			} else {
				fRepeatHeading->Show();
				fRepeat->Show();
			}
		}
		if (fKeepLocal->IsHidden(fKeepLocal) == existing) {
			if (existing)
				fKeepLocal->Show();
			else
				fKeepLocal->Hide();
		}
		fTurnOn->SetEnabled(known && !fTurningOn
			&& fPassphrase->Text()[0] != '\0'
			&& (existing || fRepeat->Text()[0] != '\0'));
	}

	CloudStorageWindow*	fWindow;
	BPopUpMenu*			fAccountMenu;
	BMenuField*			fAccount;
	BStringView*		fFound;
	BTextControl*		fPassphrase;
	BStringView*		fRepeatHeading;
	BTextControl*		fRepeat;
	BMobileKit::Switch*	fKeepLocal;
	mk::MetalButton*	fTurnOn;
	BString				fProbing;
	BString				fProbed;
	bool				fProbedExists;
	bool				fTurningOn;
};


// #pragma mark - CloudDeviceNamePage


class CloudDeviceNamePage : public BMobileKit::Settings::ModelPage {
public:
	CloudDeviceNamePage(CloudStorageWindow* window)
		:
		BMobileKit::Settings::ModelPage(B_TRANSLATE("This computer"), BMessage(kPageDeviceName)),
		fWindow(window)
	{
		fSave = new mk::MetalButton("save", B_TRANSLATE("Save"),
			new BMessage(kMsgMobileSaveDevice));
		SetRightView(fSave);
		BMobileKit::FormView* form = AddForm();
		BMessage sync;
		window->fState.FindMessage("settings_sync", &sync);
		fName = form->AddControl(new BTextControl("name", NULL,
			sync.GetString("device_name", ""),
			new BMessage(kMsgMobileSaveDevice)));
		form->AddText(B_TRANSLATE("The name other computers show when "
			"settings come from this one."));
		form->AddGlue();
	}

	virtual void AttachedToWindow()
	{
		BMobileKit::Settings::ModelPage::AttachedToWindow();
		fSave->SetTarget(this);
		fName->SetTarget(this);
		fName->MakeFocus(true);
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what != kMsgMobileSaveDevice) {
			BMobileKit::Settings::ModelPage::MessageReceived(message);
			return;
		}
		BString name(fName->Text());
		name.Trim();
		if (!name.IsEmpty()) {
			BMessage request(kCloudSetSettingsSync);
			request.AddString("device_name", name);
			BString text;
			if (CloudRequest(request, NULL, &text) != B_OK)
				fWindow->_Alert(text);
		}
		if (Settings() != NULL)
			Looper()->PostMessage(BMobileKit::Settings::kMsgMobilePageBack, this);
	}

private:
	CloudStorageWindow*	fWindow;
	BTextControl*		fName;
	mk::MetalButton*	fSave;
};


// #pragma mark - CloudStorageWindow


void
CloudStorageWindow::SetMobileView(bool mobile)
{
	fMobile->Set(mobile, [this]() {
		fMobileView = new BMobileKit::Settings::ModelNavigator(BMessage(kPageRoot),
			[this](const BMessage& key) { return _MakeMobilePage(key); });
		return fMobileView;
	});
	_RefreshMobile();
}


BMobileKit::Settings::ModelPage*
CloudStorageWindow::_MakeMobilePage(const BMessage& key)
{
	switch (key.what) {
		case kPageRoot:
			return new CloudRootPage(this);
		case kPageSync:
			return new CloudSyncPage(this);
		case kPageSyncOn:
			return new CloudSyncOnPage(this);
		case kPageDeviceName:
			return new CloudDeviceNamePage(this);
	}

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

		case kMsgMobileSyncOffConfirmed:
		{
			// from the settings sync page's sheet; the window gets the reply
			BMessage request(kCloudSetSettingsSync);
			request.AddBool("enabled", false);
			CloudServer().SendMessage(&request, this);
			return true;
		}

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
		if (key.what != kPageAccount && key.what != kPageName)
			return false;
		return !_FindAccount(key.GetString("id", NULL), account);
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
