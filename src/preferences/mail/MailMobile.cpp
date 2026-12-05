/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


/*!	The touch presentation of the E-mail preferences: the accounts and the
	general settings as rows, a page per account (its incoming and outgoing
	switches and pages) and pages with the same account, protocol and filter
	views the desktop shows. Settings are kept by the same ConfigWindow
	methods and saved with Save, as Apply does on the desktop.
*/


#include "ConfigWindow.h"

#include <Button.h>
#include <Catalog.h>
#include <CheckBox.h>
#include <ListView.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <ScrollView.h>
#include <string.h>
#include <TextControl.h>

#include <MailSettings.h>

#include "ConfigViews.h"
#include "FilterConfigView.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "MailMobile"


namespace mk = BMobileKit;


static const uint32 kPageRoot = 'emRt';
static const uint32 kPageAccount = 'emAc';
static const uint32 kPageConfig = 'emCf';

static const uint32 kMsgMobileAccount = 'emma';
static const uint32 kMsgMobileAdd = 'emad';
static const uint32 kMsgMobileCheck = 'emck';
static const uint32 kMsgMobileInterval = 'emiv';
static const uint32 kMsgMobileIntervalChosen = 'emic';
static const uint32 kMsgMobileStatus = 'emst';
static const uint32 kMsgMobileStatusChosen = 'emsc';
static const uint32 kMsgMobileMenu = 'emmn';
static const uint32 kMsgMobileSave = 'emsv';
static const uint32 kMsgMobileRevert = 'emrv';
static const uint32 kMsgMobileConfig = 'emcf';
static const uint32 kMsgMobileDirection = 'emdr';
static const uint32 kMsgMobileRemove = 'emrm';
static const uint32 kMsgMobileRemoveConfirmed = 'emrc';

// The desktop window's requests (ConfigWindow.cpp)
static const uint32 kMsgAddAccount = 'adac';
static const uint32 kMsgSaveSettings = 'svst';
static const uint32 kMsgRevertSettings = 'rvst';


static BMessage
AccountKey(BMailAccountSettings* account)
{
	BMessage key(kPageAccount);
	key.AddPointer("account", account);
	return key;
}


static const char*
AccountTitle(BMailAccountSettings* account)
{
	if (account->Name() != NULL && account->Name()[0] != '\0')
		return account->Name();
	return B_TRANSLATE("Unnamed account");
}


/*!	The Save button on the right of a page's bar, the desktop's Apply */
static mk::MetalButton*
SaveButton()
{
	return new mk::MetalButton("save", B_TRANSLATE("Save"),
		new BMessage(kMsgMobileSave));
}


// #pragma mark - MailRootPage


class MailRootPage : public BMobileKit::Settings::ModelPage {
public:
	MailRootPage(ConfigWindow* window)
		:
		BMobileKit::Settings::ModelPage(B_TRANSLATE_SYSTEM_NAME("E-mail"), BMessage(kPageRoot)),
		fWindow(window)
	{
		SetRightView(SaveButton());
		fTable = AddTable();
	}

	virtual void Refresh()
	{
		BMobileKit::Settings::TableRefill fill(fTable);
		fill.Header(B_TRANSLATE("Accounts"));
		for (int32 i = 0; i < fWindow->fAccounts.CountItems(); i++) {
			BMailAccountSettings* account = fWindow->fAccounts.ItemAt(i);
			BMessage* message = new BMessage(kMsgMobileAccount);
			message->AddPointer("account", account);
			// The address under the name, unless the name is the address
			const char* address = account->ReturnAddress();
			if (address != NULL
				&& strcmp(address, AccountTitle(account)) == 0)
				address = NULL;
			fill.Row(AccountTitle(account), address, message,
				mk::B_ROW_CHEVRON);
		}
		fill.Row(B_TRANSLATE("Add account" B_UTF8_ELLIPSIS), NULL,
			new BMessage(kMsgMobileAdd))->SetGlyph(mk::B_GLYPH_ADD);

		fill.Header(B_TRANSLATE("Checking for mail"));
		bool check = fWindow->fCheckMailCheckBox->Value() == B_CONTROL_ON;
		fill.Switch(B_TRANSLATE("Check automatically"), check,
			new BMessage(kMsgMobileCheck));
		if (check) {
			BString interval;
			interval.SetToFormat(B_TRANSLATE("%s minutes"),
				fWindow->fIntervalControl->Text());
			fill.Value(B_TRANSLATE("Check every"), interval,
				new BMessage(kMsgMobileInterval), mk::B_ROW_CHEVRON);
		}
		BMenuItem* marked = fWindow->fStatusModeField->Menu()->FindMarked();
		fill.Value(B_TRANSLATE("Notifications"),
			marked != NULL ? marked->Label() : "",
			new BMessage(kMsgMobileStatus), mk::B_ROW_CHEVRON);
		if (fWindow->fEditMenuButton->IsEnabled()) {
			fill.Row(B_TRANSLATE("Edit mailbox menu" B_UTF8_ELLIPSIS), NULL,
				new BMessage(kMsgMobileMenu), mk::B_ROW_CHEVRON);
		}

		fill.Header("");
		fill.Action(B_TRANSLATE("Revert changes"),
			new BMessage(kMsgMobileRevert), true);
		fill.Note(B_TRANSLATE("Changes take effect when you tap Save."));
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgMobileAccount:
			{
				BMailAccountSettings* account;
				if (message->FindPointer("account", (void**)&account) == B_OK
					&& Settings() != NULL)
					Settings()->Push(AccountKey(account), this);
				break;
			}

			case kMsgMobileAdd:
				fWindow->PostMessage(kMsgAddAccount);
				break;

			case kMsgMobileCheck:
			{
				BCheckBox* box = fWindow->fCheckMailCheckBox;
				box->SetValue(box->Value() == B_CONTROL_ON
					? B_CONTROL_OFF : B_CONTROL_ON);
				Refresh();
				break;
			}

			case kMsgMobileInterval:
			{
				mk::ActionSheet* sheet = new mk::ActionSheet(fWindow,
					B_TRANSLATE("Check every"));
				const int32 minutes[] = { 1, 2, 5, 10, 15, 30, 60 };
				for (size_t i = 0; i < B_COUNT_OF(minutes); i++) {
					BMessage choice(kMsgMobileIntervalChosen);
					choice.AddInt32("minutes", minutes[i]);
					BString label;
					if (minutes[i] == 1)
						label = B_TRANSLATE("Every minute");
					else {
						label.SetToFormat(B_TRANSLATE("Every %d minutes"),
							(int)minutes[i]);
					}
					sheet->AddAction(label, choice);
				}
				sheet->Open();
				break;
			}

			case kMsgMobileStatus:
			{
				BMenu* menu = fWindow->fStatusModeField->Menu();
				mk::ActionSheet* sheet = new mk::ActionSheet(fWindow,
					B_TRANSLATE("Show notifications"));
				for (int32 i = 0; i < menu->CountItems(); i++) {
					BMessage choice(kMsgMobileStatusChosen);
					choice.AddInt32("index", i);
					sheet->AddAction(menu->ItemAt(i)->Label(), choice);
				}
				sheet->Open();
				break;
			}

			case kMsgMobileMenu:
				fWindow->fEditMenuButton->Invoke();
				break;

			case kMsgMobileRevert:
				fWindow->PostMessage(kMsgRevertSettings);
				break;

			default:
				BMobileKit::Settings::ModelPage::MessageReceived(message);
		}
	}

private:
	ConfigWindow*	fWindow;
	mk::TableView*	fTable;
};


// #pragma mark - MailAccountPage


class MailAccountPage : public BMobileKit::Settings::ModelPage {
public:
	MailAccountPage(ConfigWindow* window, const BMessage& key,
		BMailAccountSettings* account)
		:
		BMobileKit::Settings::ModelPage(AccountTitle(account), key),
		fWindow(window),
		fAccount(account)
	{
		SetRightView(SaveButton());
		fTable = AddTable();
	}

	virtual void Refresh()
	{
		SetTitle(AccountTitle(fAccount));
		BMobileKit::Settings::TableRefill fill(fTable);
		fill.Header(B_TRANSLATE("Account"));
		fill.Row(B_TRANSLATE("Account settings"), fAccount->ReturnAddress(),
			_ConfigMessage(ACCOUNT_ITEM), mk::B_ROW_CHEVRON);

		fill.Header(B_TRANSLATE("Incoming"));
		fill.Switch(B_TRANSLATE("Receive mail"), fAccount->IsInboundEnabled(),
			_DirectionMessage(true));
		if (fAccount->HasInbound()) {
			fill.Row(B_TRANSLATE("Incoming server"),
				fAccount->InboundAddOnRef().name, _ConfigMessage(INBOUND_ITEM),
				mk::B_ROW_CHEVRON);
		}

		fill.Header(B_TRANSLATE("Outgoing"));
		fill.Switch(B_TRANSLATE("Send mail"), fAccount->IsOutboundEnabled(),
			_DirectionMessage(false));
		if (fAccount->HasOutbound()) {
			fill.Row(B_TRANSLATE("Outgoing server"),
				fAccount->OutboundAddOnRef().name,
				_ConfigMessage(OUTBOUND_ITEM), mk::B_ROW_CHEVRON);
		}

		fill.Header(B_TRANSLATE("Filters"));
		fill.Row(B_TRANSLATE("E-mail filters"), NULL,
			_ConfigMessage(FILTER_ITEM), mk::B_ROW_CHEVRON);

		fill.Header("");
		fill.Action(B_TRANSLATE("Delete account"),
			new BMessage(kMsgMobileRemove), true);
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgMobileConfig:
				if (Settings() != NULL) {
					BMessage key(kPageConfig);
					key.AddPointer("account", fAccount);
					key.AddInt32("type", message->GetInt32("type", 0));
					Settings()->Push(key, this);
				}
				break;

			case kMsgMobileDirection:
			{
				bool inbound = message->GetBool("inbound", true);
				bool enabled = inbound ? fAccount->IsInboundEnabled()
					: fAccount->IsOutboundEnabled();
				fWindow->_SetDirectionEnabled(fAccount, inbound, !enabled);
				Refresh();
				break;
			}

			case kMsgMobileRemove:
			{
				BString title(B_TRANSLATE("Delete %name%?"));
				title.ReplaceFirst("%name%", AccountTitle(fAccount));
				mk::ActionSheet* sheet = new mk::ActionSheet(fWindow, title);
				BMessage confirmed(kMsgMobileRemoveConfirmed);
				confirmed.AddPointer("account", fAccount);
				sheet->AddAction(B_TRANSLATE("Delete account"), confirmed,
					mk::B_ACTION_DESTRUCTIVE);
				sheet->Open();
				break;
			}

			default:
				BMobileKit::Settings::ModelPage::MessageReceived(message);
		}
	}

private:
	BMessage* _ConfigMessage(item_types type)
	{
		BMessage* message = new BMessage(kMsgMobileConfig);
		message->AddInt32("type", type);
		return message;
	}

	BMessage* _DirectionMessage(bool inbound)
	{
		BMessage* message = new BMessage(kMsgMobileDirection);
		message->AddBool("inbound", inbound);
		return message;
	}

	ConfigWindow*			fWindow;
	BMailAccountSettings*	fAccount;
	mk::TableView*			fTable;
};


// #pragma mark - MailConfigPage


/*!	One of the desktop's configuration views for an account. Like the
	desktop, the page makes the view when it is shown and the view writes
	its fields into the account when it goes away.
*/
class MailConfigPage : public BMobileKit::Settings::ModelPage {
public:
	MailConfigPage(ConfigWindow* window, const BMessage& key,
		BMailAccountSettings* account)
		:
		BMobileKit::Settings::ModelPage("", key),
		fWindow(window),
		fAccount(account),
		fType((item_types)key.GetInt32("type", ACCOUNT_ITEM)),
		fView(NULL)
	{
		switch (fType) {
			case ACCOUNT_ITEM:
				SetTitle(B_TRANSLATE("Account settings"));
				break;
			case INBOUND_ITEM:
				SetTitle(B_TRANSLATE("Incoming server"));
				break;
			case OUTBOUND_ITEM:
				SetTitle(B_TRANSLATE("Outgoing server"));
				break;
			case FILTER_ITEM:
				SetTitle(B_TRANSLATE("E-mail filters"));
				break;
		}
		SetRightView(SaveButton());

		float inset = be_plain_font->Size();
		fHolder = new BGroupView(B_VERTICAL, 0);
		fHolder->GroupLayout()->SetInsets(inset, inset, inset, inset);
		BGroupView* scrolled = new BGroupView(B_VERTICAL, 0);
		scrolled->GroupLayout()->AddView(fHolder);
		scrolled->GroupLayout()->AddItem(BSpaceLayoutItem::CreateGlue());
		ContentLayout()->AddView(new BScrollView("config scroll", scrolled,
			0, false, true, B_NO_BORDER), 1);
		_Make();
	}

	virtual ~MailConfigPage()
	{
		_Remove();
	}

	virtual void PresentationChanged(bool mobile)
	{
		// While the desktop shows the account, its own views edit it
		if (mobile)
			_Make();
		else
			_Remove();
	}

private:
	void _Make()
	{
		if (fView != NULL)
			return;
		switch (fType) {
			case ACCOUNT_ITEM:
				fView = new AccountConfigView(fAccount);
				break;
			case INBOUND_ITEM:
				fView = new ProtocolSettingsView(fAccount->InboundAddOnRef(),
					*fAccount, fAccount->InboundSettings());
				break;
			case OUTBOUND_ITEM:
				fView = new ProtocolSettingsView(fAccount->OutboundAddOnRef(),
					*fAccount, fAccount->OutboundSettings());
				break;
			case FILTER_ITEM:
				fView = new FiltersConfigView(*fAccount);
				break;
		}
		if (fView == NULL)
			return;
		fHolder->GroupLayout()->AddView(fView);
		fSizer.Apply(fView);
		fHolder->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED,
			fHolder->PreferredSize().height));
	}

	void _Remove()
	{
		if (fView == NULL)
			return;
		fSizer.Restore();
		// Detaching writes the fields into the account
		fView->RemoveSelf();
		delete fView;
		fView = NULL;
		fWindow->AccountUpdated(fAccount);
	}

	ConfigWindow*			fWindow;
	BMailAccountSettings*	fAccount;
	item_types				fType;
	BView*					fView;
	BGroupView*				fHolder;
	BMobileKit::Settings::TouchSizer		fSizer;
};


// #pragma mark - ConfigWindow


void
ConfigWindow::SetMobileView(bool mobile)
{
	if (mobile) {
		// Let the desktop's account view write its fields first
		fAccountsListView->DeselectAll();
		_ReplaceConfigView(_BuildHowToView());
		AccountUpdated(fLastSelectedAccount);
	}

	fMobile->Set(mobile, [this]() {
		fMobileView = new BMobileKit::Settings::ModelNavigator(BMessage(kPageRoot),
			[this](const BMessage& key) { return _MakeMobilePage(key); });
		return fMobileView;
	});
	_RefreshMobile();
}


BMobileKit::Settings::ModelPage*
ConfigWindow::_MakeMobilePage(const BMessage& key)
{
	if (key.what == kPageRoot)
		return new MailRootPage(this);

	BMailAccountSettings* account;
	if (key.FindPointer("account", (void**)&account) != B_OK
		|| !fAccounts.HasItem(account))
		return NULL;

	BMobileKit::Settings::ModelPage* page = NULL;
	switch (key.what) {
		case kPageAccount:
			page = new MailAccountPage(this, key, account);
			break;
		case kPageConfig:
			page = new MailConfigPage(this, key, account);
			break;
	}
	// On a tablet the list next to the page has the Save button
	if (page != NULL && fMobileView != NULL && fMobileView->IsTablet())
		page->SetRightView(NULL);
	return page;
}


bool
ConfigWindow::_MobileMessageReceived(BMessage* message)
{
	switch (message->what) {
		case BMobileKit::B_MOBILE_VIEW_CHANGED:
			SetMobileView(message->GetBool("mobile", false));
			return true;

		case kMsgMobileSave:
		{
			// Let the open pages write their fields, as the desktop's views
			// do when Apply replaces them
			if (fMobileView != NULL) {
				fMobileView->ForEachPage([](BMobileKit::Settings::ModelPage* page) {
					page->PresentationChanged(false);
					page->PresentationChanged(true);
				});
			}
			PostMessage(kMsgSaveSettings);
			BMobileKit::ShowToast(this, B_TRANSLATE("Saved"));
			return true;
		}

		case kMsgMobileIntervalChosen:
		{
			BString text;
			text << message->GetInt32("minutes", 5);
			fIntervalControl->SetText(text);
			fCheckMailCheckBox->SetValue(B_CONTROL_ON);
			_RefreshMobile();
			return true;
		}

		case kMsgMobileStatusChosen:
		{
			BMenuItem* item = fStatusModeField->Menu()->ItemAt(
				message->GetInt32("index", 0));
			if (item != NULL) {
				item->SetMarked(true);
				if (item->Message() != NULL)
					PostMessage(item->Message());
			}
			_RefreshMobile();
			return true;
		}

		case kMsgMobileRemoveConfirmed:
		{
			BMailAccountSettings* account;
			if (message->FindPointer("account", (void**)&account) == B_OK
				&& fAccounts.HasItem(account)) {
				_RemoveAccount(account);
			}
			return true;
		}
	}
	return false;
}


void
ConfigWindow::_RefreshMobile()
{
	if (fMobileView == NULL || fMobile == NULL || !fMobile->IsMobile())
		return;
	// A tablet shows the first account next to the list
	fMobileView->SetDefaultDetail(fAccounts.IsEmpty()
		? BMessage() : AccountKey(fAccounts.ItemAt(0)));
	fMobileView->Refresh();
}


void
ConfigWindow::_MobileAccountsChanged()
{
	if (fMobileView == NULL)
		return;
	// Close the pages of accounts that are gone
	fMobileView->PopWhile([this](const BMessage& key) {
		BMailAccountSettings* account;
		return key.FindPointer("account", (void**)&account) == B_OK
			&& !fAccounts.HasItem(account);
	});
	_RefreshMobile();
}


void
ConfigWindow::_SetDirectionEnabled(BMailAccountSettings* account,
	bool inbound, bool enabled)
{
	// As the desktop's context menu does
	if (inbound)
		account->SetInboundEnabled(enabled);
	else
		account->SetOutboundEnabled(enabled);
	for (int32 i = 0; i < fAccountsListView->CountItems(); i++) {
		AccountItem* item = (AccountItem*)fAccountsListView->ItemAt(i);
		if (item->Account() == account
			&& item->Type() == (inbound ? INBOUND_ITEM : OUTBOUND_ITEM)) {
			item->SetEnabled(enabled);
			fAccountsListView->InvalidateItem(i);
		}
	}
}
