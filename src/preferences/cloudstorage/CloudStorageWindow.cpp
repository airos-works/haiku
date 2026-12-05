/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "CloudStorageWindow.h"

#include <stdio.h>
#include <string.h>

#include <Alert.h>
#include <Application.h>
#include <Bitmap.h>
#include <Button.h>
#include <CardLayout.h>
#include <Catalog.h>
#include <CheckBox.h>
#include <ControlLook.h>
#include <Entry.h>
#include <File.h>
#include <FilePanel.h>
#include <FindDirectory.h>
#include <GroupLayout.h>
#include <LayoutBuilder.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <MessageRunner.h>
#include <Path.h>
#include <ListItem.h>
#include <ListView.h>
#include <PopUpMenu.h>
#include <Roster.h>
#include <Screen.h>
#include <ScrollView.h>
#include <SeparatorView.h>
#include <StringView.h>
#include <TextView.h>

#include <CloudStorage.h>
#include <MobileKit.h>

#include "AccountListView.h"
#include "AccountView.h"
#include "Messages.h"
#include "SettingsSyncView.h"
#include "SettingsSyncWindow.h"
#include "SignInWindow.h"
#include "Utilities.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "CloudStorageWindow"


static const uint32 kMsgRetry = 'wret';
static const uint32 kMsgSyncSettingsAsked = 'wssa';
static const uint32 kMsgSyncToggled = 'wsst';
static const uint32 kMsgSyncOpen = 'wsso';
static const uint32 kMsgSyncTurnOffConfirmed = 'wsto';

enum {
	kCardEmpty = 0,
	kCardAccount = 1
};


/*!	The application's icon, large: what an empty panel shows. */
class IconView : public BView {
public:
	IconView(float size)
		:
		BView("icon", B_WILL_DRAW),
		fBitmap(ProviderIconFor(""))
	{
		SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		SetExplicitSize(BSize(size - 1, size - 1));
	}

	virtual void Draw(BRect updateRect)
	{
		if (fBitmap == NULL)
			return;
		SetDrawingMode(B_OP_ALPHA);
		SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
		DrawBitmap(fBitmap, fBitmap->Bounds(), Bounds(), B_FILTER_BITMAP_BILINEAR);
	}

private:
	const BBitmap* fBitmap;
};


// #pragma mark -


CloudStorageWindow::CloudStorageWindow()
	:
	BWindow(BRect(0, 0, 100, 100), B_TRANSLATE_SYSTEM_NAME("Cloud Storage"),
		B_TITLED_WINDOW, B_ASYNCHRONOUS_CONTROLS | B_AUTO_UPDATE_SIZE_LIMITS
			| B_QUIT_ON_WINDOW_CLOSE),
	fConnected(false),
	fServerTeam(-1),
	fRetry(NULL),
	fPanel(NULL),
	fMobile(NULL),
	fMobileView(NULL)
{
	fList = new AccountListView("accounts");
	fList->SetSelectionMessage(new BMessage(kMsgAccountSelected));
	BScrollView* scroll = new BScrollView("accounts scroll", fList, 0, false,
		true);

	fAdd = new BButton("add", B_TRANSLATE("Add" B_UTF8_ELLIPSIS),
		new BMessage(kMsgAddAccount));
	fRemove = new BButton("remove", B_TRANSLATE("Remove" B_UTF8_ELLIPSIS),
		new BMessage(kMsgRemoveAccount));
	fRemove->SetEnabled(false);

	BStringView* accountsLabel = new BStringView("accounts label",
		B_TRANSLATE("Accounts"));
	accountsLabel->SetFont(be_bold_font);
	BStringView* settingsLabel = new BStringView("settings label",
		B_TRANSLATE("Sync settings for all accounts"));
	settingsLabel->SetFont(be_bold_font);

	// Settings Sync: turned on and off in a dialog of its own
	BStringView* syncLabel = new BStringView("settings sync label",
		B_TRANSLATE("Settings Sync"));
	syncLabel->SetFont(be_bold_font);
	fSyncCheck = new BCheckBox("settings sync",
		B_TRANSLATE("Sync my applications' accounts and settings with my "
			"other computers"), new BMessage(kMsgSyncToggled));
	fSyncCheck->SetExplicitAlignment(BAlignment(B_ALIGN_LEFT,
		B_ALIGN_MIDDLE));
	fSyncStatus = new BStringView("settings sync status", "");
	fSyncStatus->SetHighUIColor(B_PANEL_TEXT_COLOR, B_LIGHTEN_1_TINT);
	fSyncStatus->SetTruncation(B_TRUNCATE_END);
	fSyncStatus->SetExplicitMinSize(BSize(0, B_SIZE_UNSET));
	fSyncStatus->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
	fSyncSettings = new BButton("settings sync settings",
		B_TRANSLATE("Settings" B_UTF8_ELLIPSIS), new BMessage(kMsgSyncOpen));
	fSyncWindow = NULL;

	fAccountView = new AccountView;
	BView* cards = new BView("cards", 0);
	fCards = new BCardLayout;
	cards->SetLayout(fCards);
	fCards->AddView(_MakeEmptyCard());
	fCards->AddView(fAccountView);
	fCards->SetVisibleItem((int32)kCardEmpty);
	fHaveState = false;

	BGroupView* desktop = new BGroupView(B_VERTICAL, B_USE_DEFAULT_SPACING);
	BLayoutBuilder::Group<>(desktop)
		.SetInsets(B_USE_WINDOW_INSETS)
		.AddGroup(B_HORIZONTAL, B_USE_DEFAULT_SPACING)
			.AddGroup(B_VERTICAL, B_USE_SMALL_SPACING, 0)
				.GetLayout(&fSidebar)
				.Add(accountsLabel)
				.Add(scroll)
				.AddGroup(B_HORIZONTAL, B_USE_SMALL_SPACING)
					.Add(fAdd)
					.Add(fRemove)
					.AddGlue()
				.End()
			.End()
			.Add(cards, 1)
		.End()
		.Add(new BSeparatorView(B_HORIZONTAL))
		.AddGroup(B_VERTICAL, B_USE_SMALL_SPACING, 0)
			.Add(syncLabel)
			.AddGroup(B_HORIZONTAL, B_USE_DEFAULT_SPACING)
				.AddGroup(B_VERTICAL, 0, 1.0f)
					.Add(fSyncCheck)
					.Add(fSyncStatus)
				.End()
				.AddGlue()
				.Add(fSyncSettings)
			.End()
		.End()
		.Add(new BSeparatorView(B_HORIZONTAL))
		.AddGroup(B_VERTICAL, B_USE_SMALL_SPACING, 0)
			.Add(settingsLabel)
			.Add(_MakeSettings())
		.End();
	fSidebar->SetVisible(false);
	BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
		.Add(desktop);

	_LoadFrame();
	_Connect();

	fMobile = new BMobileKit::Settings::ModelWindowPresentation(this);
	BMobileKit::PrepareWindow(this, [this](bool mobile) {
		SetMobileView(mobile);
	});
}


CloudStorageWindow::~CloudStorageWindow()
{
	fMobileView = NULL;
	delete fMobile;
	fMobile = NULL;
	delete fRetry;
	delete fPanel;
}


bool
CloudStorageWindow::QuitRequested()
{
	// Under the shell the window fills the screen; keep the desktop's frame
	if (fMobile == NULL || !fMobile->IsMobile())
		_SaveFrame();
	if (fSignIn.IsValid())
		fSignIn.SendMessage(B_QUIT_REQUESTED);
	BMessenger server(kCloudStorageServerSignature);
	if (server.IsValid()) {
		BMessage unsubscribe(kCloudUnsubscribe);
		unsubscribe.AddMessenger("target", BMessenger(this));
		server.SendMessage(&unsubscribe, (BHandler*)NULL);
	}
	return true;
}


BView*
CloudStorageWindow::_MakeEmptyCard()
{
	fEmptyTitle = new BStringView("empty title", "");
	BFont bold(be_bold_font);
	bold.SetSize(be_plain_font->Size() * 1.25f);
	fEmptyTitle->SetFont(&bold);
	fEmptyTitle->SetAlignment(B_ALIGN_CENTER);
	fEmptyTitle->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));

	fEmptyText = new BTextView("empty text");
	fEmptyText->MakeEditable(false);
	fEmptyText->MakeSelectable(false);
	fEmptyText->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	fEmptyText->SetLowUIColor(B_PANEL_BACKGROUND_COLOR);
	rgb_color color = ui_color(B_PANEL_TEXT_COLOR);
	fEmptyText->SetFontAndColor(be_plain_font, B_FONT_ALL, &color);
	fEmptyText->SetAlignment(B_ALIGN_CENTER);
	fEmptyText->SetExplicitMinSize(BSize(be_plain_font->Size() * 24,
		B_SIZE_UNSET));
	fEmptyText->SetExplicitMaxSize(BSize(be_plain_font->Size() * 32,
		B_SIZE_UNLIMITED));

	fEmptyAdd = new BButton("empty add",
		B_TRANSLATE("Add account" B_UTF8_ELLIPSIS),
		new BMessage(kMsgAddAccount));

	BView* card = new BView("empty", 0);
	card->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	float icon = be_control_look->ComposeIconSize(64).Width() + 1;
	BLayoutBuilder::Group<>(card, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.AddGlue()
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(new IconView(icon))
			.AddGlue()
		.End()
		.Add(fEmptyTitle)
		.AddGroup(B_HORIZONTAL, B_USE_DEFAULT_SPACING, 0)
			.AddGlue()
			.Add(fEmptyText, 0)
			.AddGlue()
		.End()
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(fEmptyAdd)
			.AddGlue()
		.End()
		.AddGlue();
	return card;
}


BMenuField*
CloudStorageWindow::_MakeMenu(const char* name, const char* label,
	const char* field, const int32* values, const char* const* labels,
	int32 count, BPopUpMenu** _menu)
{
	BPopUpMenu* menu = new BPopUpMenu(name);
	for (int32 i = 0; i < count; i++) {
		BMessage* message = new BMessage(kMsgSettingChanged);
		message->AddInt32(field, values[i]);
		menu->AddItem(new BMenuItem(B_TRANSLATE_NOCOLLECT(labels[i]),
			message));
	}
	*_menu = menu;
	return new BMenuField(name, label, menu);
}


BView*
CloudStorageWindow::_MakeSettings()
{
	static const int32 kIntervals[] = { 1, 5, 15, 30, 60, 0 };
	static const char* const kIntervalLabels[] = {
		B_TRANSLATE_MARK("Every minute"),
		B_TRANSLATE_MARK("Every 5 minutes"),
		B_TRANSLATE_MARK("Every 15 minutes"),
		B_TRANSLATE_MARK("Every 30 minutes"),
		B_TRANSLATE_MARK("Every hour"),
		B_TRANSLATE_MARK("Manually")
	};
	static const int32 kLimits[] = { 0, 128, 512, 1024, 5120, 20480 };
	static const char* const kLimitLabels[] = {
		B_TRANSLATE_MARK("No limit"),
		B_TRANSLATE_MARK("128 KiB per second"),
		B_TRANSLATE_MARK("512 KiB per second"),
		B_TRANSLATE_MARK("1 MiB per second"),
		B_TRANSLATE_MARK("5 MiB per second"),
		B_TRANSLATE_MARK("20 MiB per second")
	};

	BMenuField* interval = _MakeMenu("interval",
		B_TRANSLATE("Check cloud for changes:"), "interval", kIntervals,
		kIntervalLabels, 6, &fIntervalMenu);
	BMenuField* upload = _MakeMenu("upload limit", B_TRANSLATE("Upload limit:"),
		"upload_limit", kLimits, kLimitLabels, 6, &fUploadMenu);
	BMenuField* download = _MakeMenu("download limit",
		B_TRANSLATE("Download limit:"), "download_limit", kLimits, kLimitLabels, 6,
		&fDownloadMenu);

	BMessage* message = new BMessage(kMsgSettingChanged);
	message->AddString("check", "watch");
	fWatch = new BCheckBox("watch",
		B_TRANSLATE("Sync when local files change"), message);
	message = new BMessage(kMsgSettingChanged);
	message->AddString("check", "autostart");
	fAutostart = new BCheckBox("autostart",
		B_TRANSLATE("Start syncing at login"), message);
	message = new BMessage(kMsgSettingChanged);
	message->AddString("check", "notify");
	fNotify = new BCheckBox("notify",
		B_TRANSLATE("Notify me about sync problems and conflicts"),
		message);

	BView* view = new BView("settings", 0);
	view->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	BLayoutBuilder::Group<>(view, B_HORIZONTAL, B_USE_BIG_SPACING)
		.SetInsets(0)
		.AddGroup(B_VERTICAL, B_USE_SMALL_SPACING)
			.Add(fWatch)
			.Add(fAutostart)
			.Add(fNotify)
		.End()
		.AddGlue()
		.AddGrid(B_USE_DEFAULT_SPACING, B_USE_SMALL_SPACING)
			.Add(interval->CreateLabelLayoutItem(), 0, 0)
			.Add(interval->CreateMenuBarLayoutItem(), 1, 0)
			.Add(upload->CreateLabelLayoutItem(), 0, 1)
			.Add(upload->CreateMenuBarLayoutItem(), 1, 1)
			.Add(download->CreateLabelLayoutItem(), 0, 2)
			.Add(download->CreateMenuBarLayoutItem(), 1, 2)
		.End();
	return view;
}


/*!	Finds the server, starting it, and asks for its state and for news of
	every change. Tried again while it does not answer.
*/
void
CloudStorageWindow::_Connect()
{
	BMessage subscribe(kCloudSubscribe);
	subscribe.AddMessenger("target", BMessenger(this));
	BMessage reply;
	status_t error = CloudRequest(subscribe, &reply);
	fConnected = error == B_OK;
	// A look every few seconds: the server may go away under the window
	// (it is started again then).
	if (fRetry == NULL) {
		BMessage retry(kMsgRetry);
		fRetry = new BMessageRunner(BMessenger(this), &retry, 3000000);
	}
	if (fConnected) {
		fServerTeam = BMessenger(kCloudStorageServerSignature).Team();
		_StateChanged(&reply);
		return;
	}
	fEmptyTitle->SetText(B_TRANSLATE("Cloud Storage is not running"));
	fEmptyText->SetText(B_TRANSLATE("Its server, cloud_storage_server, does "
		"not answer."));
	fEmptyAdd->SetEnabled(false);
	fAdd->SetEnabled(false);
	fCards->SetVisibleItem((int32)kCardEmpty);
	_RefreshMobile();
}


bool
CloudStorageWindow::_FindAccount(const char* id, BMessage& account) const
{
	if (id == NULL)
		return false;
	for (int32 i = 0; fState.FindMessage("account", i, &account) == B_OK;
			i++) {
		if (strcmp(account.GetString("id", ""), id) == 0)
			return true;
	}
	return false;
}


void
CloudStorageWindow::_StateChanged(BMessage* state)
{
	fState = *state;
	int32 engine = state->GetInt32("engine", kCloudEngineReady);
	bool usable = engine == kCloudEngineReady;

	// Accounts that are only being signed in to are the sign-in window's.
	BMessage shown;
	BMessage account;
	for (int32 i = 0; state->FindMessage("account", i, &account) == B_OK;
			i++) {
		if (account.GetInt32("state", 0) == kCloudStateSigningIn
			&& account.GetBool("new", false)) {
			continue;
		}
		shown.AddMessage("account", &account);
	}
	const char* selected = fList->SelectedID();
	BString keep(selected != NULL ? selected : "");
	fList->SetAccounts(shown);
	fSidebar->SetVisible(fList->CountItems() > 0);
	_UpdateSync(*state);
	_AskAboutSettings(*state);
	if (fList->CurrentSelection() < 0 && fList->CountItems() > 0) {
		if (!keep.IsEmpty())
			fList->SelectID(keep);
		if (fList->CurrentSelection() < 0)
			fList->Select(0);
	}

	fAdd->SetEnabled(usable);
	fEmptyAdd->SetEnabled(usable);
	if (engine == kCloudEngineMissing) {
		fEmptyTitle->SetText(B_TRANSLATE("rclone is not installed"));
		fEmptyText->SetText(B_TRANSLATE("Cloud Storage syncs with rclone, "
			"which comes with air/OS as the package \"rclone\". Install it "
			"with HaikuDepot or \"pkgman install rclone\"."));
	} else if (engine == kCloudEngineFailed) {
		fEmptyTitle->SetText(B_TRANSLATE("Cloud Storage cannot sync"));
		fEmptyText->SetText(state->GetString("engine_message", ""));
	} else {
		fEmptyTitle->SetText(B_TRANSLATE("Connect a cloud account"));
		fEmptyText->SetText(B_TRANSLATE("Sync a local folder with your cloud storage."));
	}

	BMessage settings;
	if (state->FindMessage("settings", &settings) == B_OK)
		_UpdateSettings(settings);
	_UpdateSelection();
	_MobileStateChanged();
}


/*!	Asks whether an account that was added since the window opened has
	settings of other computers: then the window offers to turn on settings
	sync with it.
*/
void
CloudStorageWindow::_AskAboutSettings(const BMessage& state)
{
	BMessage sync;
	bool enabled = state.FindMessage("settings_sync", &sync) == B_OK
		&& sync.GetBool("enabled", false);
	BMessage account;
	for (int32 i = 0; state.FindMessage("account", i, &account) == B_OK;
			i++) {
		const char* id = account.GetString("id", "");
		int32 accountState = account.GetInt32("state", 0);
		bool ready = accountState != kCloudStateSigningIn
			&& accountState != kCloudStateNeedsSignIn;
		if (fHaveState && !ready)
			continue;
		if (fReadyAccounts.HasString(id))
			continue;
		fReadyAccounts.Add(id);
		if (!fHaveState || enabled)
			continue;
		BMessage probe(kCloudSettingsSyncProbe);
		probe.AddString("account", id);
		CloudServer().SendMessage(&probe, this);
	}
	fHaveState = true;
}


/*!	The Settings Sync row: on or off, how it goes, and the dialog when it
	is open.
*/
void
CloudStorageWindow::_UpdateSync(const BMessage& state)
{
	BMessage sync;
	bool enabled = state.FindMessage("settings_sync", &sync) == B_OK
		&& sync.GetBool("enabled", false);
	bool usable = state.GetInt32("engine", kCloudEngineReady)
		== kCloudEngineReady;
	BMessage accounts;
	SettingsSyncAccounts(state, accounts);
	bool haveAccount = accounts.HasMessage("account");

	fSyncCheck->SetValue(enabled ? B_CONTROL_ON : B_CONTROL_OFF);
	fSyncCheck->SetEnabled(enabled || (usable && haveAccount));
	fSyncSettings->SetEnabled(enabled);
	BString status;
	if (enabled)
		status = SettingsSyncStatusText(sync);
	else if (!haveAccount)
		status = B_TRANSLATE("Add a cloud account to keep your settings in.");
	else {
		status = B_TRANSLATE("Set up a new computer by signing in to your "
			"cloud account: your applications come with their accounts.");
	}
	if (status != fSyncStatus->Text())
		fSyncStatus->SetText(status);
	fSyncStatus->SetToolTip(status);

	if (fSyncWindow != NULL) {
		BMessage forward(state);
		forward.what = kMsgSettingsSyncWindowState;
		BMessenger(fSyncWindow).SendMessage(&forward);
	}
}


void
CloudStorageWindow::_OpenSyncWindow(const char* account)
{
	if (fSyncWindow != NULL) {
		fSyncWindow->Activate();
		return;
	}
	fSyncWindow = new SettingsSyncWindow(this, fState, account);
	fSyncWindow->Show();
}


/*!	A request whose reply comes to the window, which tells about failures */
void
CloudStorageWindow::_SendSync(BMessage& request)
{
	status_t status = CloudServer().SendMessage(&request, this);
	if (status != B_OK)
		_Alert(B_TRANSLATE("Cloud Storage's server does not answer."));
}


void
CloudStorageWindow::_UpdateSelection()
{
	BMessage account;
	const char* id = fList->SelectedID();
	bool usable = fState.GetInt32("engine", kCloudEngineReady)
		== kCloudEngineReady;
	if (id == NULL || !usable || !_FindAccount(id, account)) {
		fCards->SetVisibleItem((int32)kCardEmpty);
		fRemove->SetEnabled(id != NULL);
		return;
	}
	fAccountView->SetAccount(account, fState.GetInt64("serial", 0));
	fCards->SetVisibleItem((int32)kCardAccount);
	fRemove->SetEnabled(true);
}


static void
mark_value(BPopUpMenu* menu, const char* field, int32 value)
{
	for (int32 i = 0; i < menu->CountItems(); i++) {
		BMenuItem* item = menu->ItemAt(i);
		if (item->Message() != NULL
			&& item->Message()->GetInt32(field, -1) == value) {
			if (!item->IsMarked())
				item->SetMarked(true);
			return;
		}
	}
	// a value set by other means: nothing in the menu is it
	BMenuItem* marked = menu->FindMarked();
	if (marked != NULL)
		marked->SetMarked(false);
}


void
CloudStorageWindow::_UpdateSettings(const BMessage& settings)
{
	mark_value(fIntervalMenu, "interval", settings.GetInt32("interval", 15));
	mark_value(fUploadMenu, "upload_limit",
		settings.GetInt32("upload_limit", 0));
	mark_value(fDownloadMenu, "download_limit",
		settings.GetInt32("download_limit", 0));
	fWatch->SetValue(settings.GetBool("watch", true));
	fAutostart->SetValue(settings.GetBool("autostart", true));
	fNotify->SetValue(settings.GetBool("notify", true));
}


void
CloudStorageWindow::_OpenSignIn(const char* accountID)
{
	if (fSignIn.IsValid()) {
		BMessage activate(B_SET_PROPERTY);
		// one sign-in at a time: show the one that is open
		BWindow* window = NULL;
		for (int32 i = 0; (window = be_app->WindowAt(i)) != NULL; i++) {
			if (BMessenger(window) == fSignIn) {
				window->Activate();
				return;
			}
		}
	}
	SignInWindow* window = new SignInWindow(this, fState, accountID);
	fSignIn = BMessenger(window);
	window->Show();
}


void
CloudStorageWindow::_Alert(const char* text)
{
	BAlert* alert = new BAlert(B_TRANSLATE("Cloud Storage"), text,
		B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
	alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
	alert->Go(NULL);
}


void
CloudStorageWindow::MessageReceived(BMessage* message)
{
	if (_MobileMessageReceived(message))
		return;

	switch (message->what) {
		case kCloudStateChanged:
			_StateChanged(message);
			break;

		case kMsgRetry:
		{
			// gone, or another one than the one that knows this window
			BMessenger server(kCloudStorageServerSignature);
			if (!fConnected || !server.IsValid()
				|| server.Team() != fServerTeam) {
				_Connect();
			}
			break;
		}

		case kMsgAccountSelected:
			_UpdateSelection();
			break;

		case kMsgSyncToggled:
		{
			// The box shows what the server says: turning on asks for the
			// account and passphrase, turning off whether to.
			BMessage sync;
			bool enabled = fState.FindMessage("settings_sync", &sync) == B_OK
				&& sync.GetBool("enabled", false);
			fSyncCheck->SetValue(enabled ? B_CONTROL_ON : B_CONTROL_OFF);
			if (!enabled) {
				_OpenSyncWindow(NULL);
				break;
			}
			BAlert* alert = new BAlert(B_TRANSLATE("Turn off Settings Sync"),
				B_TRANSLATE("Stop syncing settings on this computer?\n\n"
					"The settings stay as they are here and in the cloud, and "
					"other computers go on syncing them."),
				B_TRANSLATE("Cancel"), B_TRANSLATE("Turn off"), NULL,
				B_WIDTH_AS_USUAL, B_WARNING_ALERT);
			alert->SetShortcut(0, B_ESCAPE);
			alert->Go(new BInvoker(new BMessage(kMsgSyncTurnOffConfirmed),
				this));
			break;
		}

		case kMsgSyncTurnOffConfirmed:
		{
			if (message->GetInt32("which", 0) != 1)
				break;
			BMessage request(kCloudSetSettingsSync);
			request.AddBool("enabled", false);
			_SendSync(request);
			break;
		}

		case kMsgSyncOpen:
			_OpenSyncWindow(NULL);
			break;

		case kMsgSettingsSyncWindowClosed:
			fSyncWindow = NULL;
			break;

		// the server's replies to what the window or the mobile pages asked
		case kCloudSetSettingsSync:
		case kCloudSettingsSyncNow:
		case kCloudSettingsSyncApply:
		{
			status_t error = message->GetInt32("error", B_ERROR);
			if (error != B_OK) {
				BString text(message->GetString("message", ""));
				if (text.IsEmpty())
					text = strerror(error);
				_Alert(text);
			}
			break;
		}

		case kCloudSettingsSyncProbe:
		{
			// an account added since the window opened has settings of
			// other computers
			BString id(message->GetString("account", ""));
			BMessage sync;
			if (message->GetInt32("error", B_ERROR) != B_OK
				|| !message->GetBool("exists", false)
				|| (fState.FindMessage("settings_sync", &sync) == B_OK
					&& sync.GetBool("enabled", false))) {
				break;
			}
			BString text;
			text.SetToFormat(B_TRANSLATE("\"%s\" has the settings of your "
				"other computers.\n\nTurn on Settings Sync to get your "
				"applications' accounts and settings on this computer too."),
				SettingsSyncAccountName(fState, id).String());
			BAlert* alert = new BAlert(B_TRANSLATE("Settings Sync"), text,
				B_TRANSLATE("Not now"), B_TRANSLATE("Set up" B_UTF8_ELLIPSIS),
				NULL, B_WIDTH_AS_USUAL, B_INFO_ALERT);
			alert->SetShortcut(0, B_ESCAPE);
			BMessage* invoke = new BMessage(kMsgSyncSettingsAsked);
			invoke->AddString("account", id);
			alert->Go(new BInvoker(invoke, this));
			break;
		}

		case kMsgSyncSettingsAsked:
			if (message->GetInt32("which", 0) != 1)
				break;
			_OpenSyncWindow(message->GetString("account", ""));
			break;

		case kMsgAddAccount:
			_OpenSignIn(NULL);
			break;

		case kMsgSignInAgain:
			_OpenSignIn(message->GetString("id", fList->SelectedID()));
			break;

		case kMsgShowAccount:
			fList->SelectID(message->GetString("id", ""));
			_UpdateSelection();
			break;

		case kMsgRemoveAccount:
		{
			BMessage account;
			if (!_FindAccount(fList->SelectedID(), account))
				break;
			BString text;
			text.SetToFormat(B_TRANSLATE("Remove the account \"%s\"?\n\n"
				"Its folder %s and the files in it stay on this computer, "
				"and nothing is deleted in the cloud. They just stop "
				"syncing."), account.GetString("name", ""),
				account.GetString("folder", ""));
			BAlert* alert = new BAlert(B_TRANSLATE("Remove account"), text,
				B_TRANSLATE("Cancel"), B_TRANSLATE("Remove"), NULL,
				B_WIDTH_AS_USUAL, B_WARNING_ALERT);
			alert->SetShortcut(0, B_ESCAPE);
			BMessage* invoke = new BMessage(kMsgRemoveConfirmed);
			invoke->AddString("id", account.GetString("id", ""));
			alert->Go(new BInvoker(invoke, this));
			break;
		}

		case kMsgRemoveConfirmed:
		{
			if (message->GetInt32("which", 0) != 1)
				break;
			BMessage request(kCloudRemoveAccount);
			request.AddString("id", message->GetString("id", ""));
			BString text;
			if (CloudRequest(request, NULL, &text) != B_OK)
				_Alert(text);
			break;
		}

		case kMsgOpenFolder:
		{
			BMessage account;
			if (!_FindAccount(fList->SelectedID(), account))
				break;
			entry_ref ref;
			if (get_ref_for_path(account.GetString("folder", ""), &ref) != B_OK
				|| !BEntry(&ref).Exists()) {
				_Alert(B_TRANSLATE("The folder is not there yet. It is made "
					"when the account starts syncing."));
				break;
			}
			be_roster->Launch(&ref);
			break;
		}

		case kMsgChangeFolder:
		{
			const char* id = fList->SelectedID();
			if (id == NULL)
				break;
			fPendingID = id;
			if (fPanel == NULL) {
				fPanel = new BFilePanel(B_OPEN_PANEL, new BMessenger(this),
					NULL, B_DIRECTORY_NODE, false,
					new BMessage(kMsgFolderChosen), NULL, true);
				fPanel->SetButtonLabel(B_DEFAULT_BUTTON,
					B_TRANSLATE("Choose"));
				fPanel->Window()->SetTitle(B_TRANSLATE("Folder to sync to"));
			}
			fPanel->Show();
			break;
		}

		case kMsgFolderChosen:
		{
			entry_ref ref;
			BMessage account;
			if (message->FindRef("refs", &ref) != B_OK
				|| !_FindAccount(fPendingID, account)) {
				break;
			}
			BPath path(&ref);
			fPendingFolder = path.Path();
			if (fPendingFolder == account.GetString("folder", ""))
				break;
			BString text;
			text.SetToFormat(B_TRANSLATE("Sync \"%s\" to %s from now on?\n\n"
				"What is in that folder is merged with the account. The "
				"files in the folder used so far, %s, stay where they are; "
				"move them yourself if you want them in the new place."),
				account.GetString("name", ""), fPendingFolder.String(),
				account.GetString("folder", ""));
			BAlert* alert = new BAlert(B_TRANSLATE("Change folder"), text,
				B_TRANSLATE("Cancel"), B_TRANSLATE("Change"), NULL,
				B_WIDTH_AS_USUAL, B_WARNING_ALERT);
			alert->SetShortcut(0, B_ESCAPE);
			alert->Go(new BInvoker(new BMessage(kMsgFolderConfirmed), this));
			break;
		}

		case kMsgFolderConfirmed:
		{
			if (message->GetInt32("which", 0) != 1)
				break;
			BMessage request(kCloudSetAccount);
			request.AddString("id", fPendingID);
			request.AddString("folder", fPendingFolder);
			BString text;
			if (CloudRequest(request, NULL, &text) != B_OK)
				_Alert(text);
			break;
		}

		case kMsgSettingChanged:
		{
			BMessage request(kCloudSetSettings);
			int32 value;
			if (message->FindInt32("interval", &value) == B_OK)
				request.AddInt32("interval", value);
			if (message->FindInt32("upload_limit", &value) == B_OK)
				request.AddInt32("upload_limit", value);
			if (message->FindInt32("download_limit", &value) == B_OK)
				request.AddInt32("download_limit", value);
			const char* check = message->GetString("check", NULL);
			if (check != NULL) {
				BCheckBox* box = dynamic_cast<BCheckBox*>(FindView(check));
				if (box != NULL)
					request.AddBool(check, box->Value() == B_CONTROL_ON);
			}
			BString text;
			if (CloudRequest(request, NULL, &text) != B_OK)
				_Alert(text);
			break;
		}

		default:
			BWindow::MessageReceived(message);
	}
}


void
CloudStorageWindow::_LoadFrame()
{
	BPath path;
	BMessage settings;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) == B_OK
		&& path.Append(kCloudStorageSettingsDirectory) == B_OK
		&& path.Append("window") == B_OK) {
		BFile file(path.Path(), B_READ_ONLY);
		if (file.InitCheck() == B_OK)
			settings.Unflatten(&file);
	}
	// The layout knows how small the window may be.
	BSize size = GetLayout()->PreferredSize();
	ResizeTo(size.width, size.height);
	BPoint position;
	if (settings.FindPoint("position", &position) == B_OK) {
		MoveTo(position);
		MoveOnScreen(B_MOVE_IF_PARTIALLY_OFFSCREEN);
	} else
		CenterOnScreen();
	BSize stored;
	if (settings.FindSize("size", &stored) == B_OK
		&& stored.width >= size.width && stored.height >= size.height) {
		BRect screen = BScreen(this).Frame();
		ResizeTo(min_c(stored.width, screen.Width() - 20),
			min_c(stored.height, screen.Height() - 40));
	}
}


void
CloudStorageWindow::_SaveFrame()
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK
		|| path.Append(kCloudStorageSettingsDirectory) != B_OK) {
		return;
	}
	create_directory(path.Path(), 0700);
	path.Append("window");
	BMessage settings;
	settings.AddPoint("position", Frame().LeftTop());
	settings.AddSize("size", Frame().Size());
	BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if (file.InitCheck() == B_OK)
		settings.Flatten(&file);
}
