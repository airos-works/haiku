/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


/*!	The touch presentation of the Network preferences: the interfaces in
	service order, the services and other settings of the add-ons as rows,
	a page per interface (its status, addresses and link, and the add-ons'
	pages for it) and a page per add-on item that shows the add-on's own
	settings view, the same object the desktop shows.
*/


#include "NetworkWindow.h"

#include <Catalog.h>
#include <CheckBox.h>
#include <Deskbar.h>
#include <MessageRunner.h>
#include <OutlineListView.h>
#include <Roster.h>
#include <ScrollView.h>
#include <StringItem.h>

#include <MobileKit.h>

#include "InterfaceListItem.h"
#include "InterfaceView.h"
#include "ServiceListItem.h"
#include "ServiceOrderWindow.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "NetworkMobile"


namespace mk = BMobileKit;


static const uint32 kPageRoot = 'npRt';
static const uint32 kPageInterface = 'npIf';
static const uint32 kPageAddOn = 'npAo';

static const uint32 kMsgMobileInterface = 'nmIf';
static const uint32 kMsgMobileAddOn = 'nmAo';
static const uint32 kMsgMobileReplicant = 'nmRp';
static const uint32 kMsgMobileServiceOrder = 'nmSo';
static const uint32 kMsgMobileRevert = 'nmRv';
static const uint32 kMsgMobileToggle = 'nmTg';
static const uint32 kMsgMobileWiFi = 'nmWf';
static const uint32 kMsgMobilePulse = 'nmPl';

// The desktop window's requests (NetworkWindow.cpp)
static const uint32 kMsgRevert = 'rvrt';
static const uint32 kMsgToggleReplicant = 'trep';
static const uint32 kMsgEditServiceOrder = 'eSvO';


static BMessage
AddOnKey(BNetworkSettingsItem* item, const char* title)
{
	BMessage key(kPageAddOn);
	key.AddPointer("item", item);
	key.AddString("title", title);
	return key;
}


static const char*
ItemLabel(const BListItem* item)
{
	if (const BNetworkInterfaceListItem* listItem
			= dynamic_cast<const BNetworkInterfaceListItem*>(item))
		return listItem->Label();
	if (const ServiceListItem* listItem
			= dynamic_cast<const ServiceListItem*>(item))
		return listItem->Label();
	if (const BStringItem* stringItem = dynamic_cast<const BStringItem*>(item))
		return stringItem->Text();
	return "";
}


// #pragma mark - NetworkRootPage


class NetworkRootPage : public BMobileKit::Settings::ModelPage {
public:
	NetworkRootPage(NetworkWindow* window)
		:
		BMobileKit::Settings::ModelPage(B_TRANSLATE_SYSTEM_NAME("Network"), BMessage(kPageRoot)),
		fWindow(window)
	{
		fTable = AddTable();
	}

	virtual void Refresh()
	{
		BOutlineListView* list = fWindow->fListView;
		BMobileKit::Settings::TableRefill fill(fTable);

		fill.Header(B_TRANSLATE("Interfaces"));
		int32 interfaces = 0;
		for (int32 i = 0; i < list->FullListCountItems(); i++) {
			InterfaceListItem* item = dynamic_cast<InterfaceListItem*>(
				list->FullListItemAt(i));
			if (item == NULL)
				continue;
			BString detail(item->StateText());
			if (item->Subtitle()[0] != '\0')
				detail << " " B_UTF8_BULLET " " << item->Subtitle();
			BMessage* message = new BMessage(kMsgMobileInterface);
			message->AddString("name", item->Name());
			mk::TableRow* row = fill.Row(item->DeviceName(), detail, message,
				mk::B_ROW_CHEVRON);
			if (item->Icon() != NULL)
				row->SetIcon(item->Icon());
			interfaces++;
		}
		if (interfaces == 0)
			fill.Note(B_TRANSLATE("No network interfaces found."));

		_AddSection(fill, fWindow->fServicesItem);
		_AddSection(fill, fWindow->fDialUpItem);
		_AddSection(fill, fWindow->fVPNItem);
		_AddSection(fill, fWindow->fOtherItem);

		fill.Header(B_TRANSLATE("Options"));
		fill.Row(B_TRANSLATE("Service order"),
			B_TRANSLATE("Which connection carries the traffic"),
			new BMessage(kMsgMobileServiceOrder), mk::B_ROW_CHEVRON);
		fill.Switch(B_TRANSLATE("Status in Deskbar"),
			fWindow->fShowReplicantCheckBox->Value() == B_CONTROL_ON,
			new BMessage(kMsgMobileReplicant));
		if (fWindow->fRevertButton->IsEnabled()) {
			fill.Action(B_TRANSLATE("Revert changes"),
				new BMessage(kMsgMobileRevert), true);
		}
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgMobileInterface:
			{
				BMessage key(kPageInterface);
				key.AddString("name", message->GetString("name", ""));
				if (Settings() != NULL)
					Settings()->Push(key, this);
				break;
			}

			case kMsgMobileAddOn:
			{
				BNetworkSettingsItem* item;
				if (message->FindPointer("item", (void**)&item) == B_OK
					&& Settings() != NULL) {
					Settings()->Push(AddOnKey(item,
						message->GetString("title", "")), this);
				}
				break;
			}

			case kMsgMobileServiceOrder:
				fWindow->PostMessage(kMsgEditServiceOrder);
				break;

			case kMsgMobileReplicant:
			{
				BCheckBox* box = fWindow->fShowReplicantCheckBox;
				box->SetValue(box->Value() == B_CONTROL_ON
					? B_CONTROL_OFF : B_CONTROL_ON);
				BMessage toggle(kMsgToggleReplicant);
				toggle.AddInt32("be:value", box->Value());
				fWindow->PostMessage(&toggle);
				Refresh();
				break;
			}

			case kMsgMobileRevert:
				fWindow->PostMessage(kMsgRevert);
				break;

			default:
				BMobileKit::Settings::ModelPage::MessageReceived(message);
		}
	}

private:
	void _AddSection(BMobileKit::Settings::TableRefill& fill, BListItem* section)
	{
		if (section == NULL)
			return;
		BOutlineListView* list = fWindow->fListView;
		int32 count = list->CountItemsUnder(section, true);
		if (count == 0)
			return;
		fill.Header(ItemLabel(section));
		for (int32 i = 0; i < count; i++) {
			BListItem* listItem = list->ItemUnderAt(section, true, i);
			BNetworkSettingsItem* item = fWindow->_SettingsItemFor(listItem);
			if (item == NULL)
				continue;
			const char* label = ItemLabel(listItem);
			BMessage* message = new BMessage(kMsgMobileAddOn);
			message->AddPointer("item", item);
			message->AddString("title", label);
			ServiceListItem* service = dynamic_cast<ServiceListItem*>(
				listItem);
			if (service != NULL) {
				fill.Value(label, service->Enabled() ? B_TRANSLATE("On")
					: B_TRANSLATE("Off"), message, mk::B_ROW_CHEVRON);
			} else
				fill.Row(label, NULL, message, mk::B_ROW_CHEVRON);
		}
	}

	NetworkWindow*	fWindow;
	mk::TableView*	fTable;
};


// #pragma mark - NetworkInterfacePage


/*!	What the desktop's InterfaceView shows, as rows: the page keeps an
	InterfaceView of its own (hidden) and reads its rows every second.
*/
class NetworkInterfacePage : public BMobileKit::Settings::ModelPage {
public:
	NetworkInterfacePage(NetworkWindow* window, const BMessage& key,
		InterfaceListItem* item)
		:
		BMobileKit::Settings::ModelPage(item->DeviceName(), key),
		fWindow(window),
		fItem(item),
		fRunner(NULL)
	{
		fTable = AddTable();
		fView = new InterfaceView();
		fView->SetTo(item->Name());
		ContentLayout()->AddView(fView, 0);
		fView->Hide();
	}

	virtual ~NetworkInterfacePage()
	{
		delete fRunner;
	}

	virtual void AttachedToWindow()
	{
		BMobileKit::Settings::ModelPage::AttachedToWindow();
		BMessage pulse(kMsgMobilePulse);
		fRunner = new BMessageRunner(BMessenger(this), &pulse, 1000000);
		Refresh();
	}

	virtual void DetachedFromWindow()
	{
		delete fRunner;
		fRunner = NULL;
		BMobileKit::Settings::ModelPage::DetachedFromWindow();
	}

	virtual void Refresh()
	{
		if (Window() == NULL)
			return;
		fView->Update();
		BMessage rows;
		fView->GetRows(rows);

		BMobileKit::Settings::TableRefill fill(fTable);
		fill.Header(B_TRANSLATE("Status"));
		fill.Value(B_TRANSLATE("Status"), rows.GetString("status", ""));
		const char* label;
		for (int32 i = 0; rows.FindString("label", i, &label) == B_OK; i++)
			fill.Value(label, rows.GetString("value", i, ""));

		// The add-ons' settings for this interface (IPv4, IPv6, ...)
		BOutlineListView* list = fWindow->fListView;
		int32 count = list->CountItemsUnder(fItem, true);
		if (count > 0)
			fill.Header(B_TRANSLATE("Configure"));
		for (int32 i = 0; i < count; i++) {
			BListItem* listItem = list->ItemUnderAt(fItem, true, i);
			BNetworkSettingsItem* item = fWindow->_SettingsItemFor(listItem);
			if (item == NULL)
				continue;
			const char* title = ItemLabel(listItem);
			BMessage* message = new BMessage(kMsgMobileAddOn);
			message->AddPointer("item", item);
			message->AddString("title", title);
			fill.Row(title, NULL, message, mk::B_ROW_CHEVRON);
		}
		if (fItem->Type() == B_NETWORK_INTERFACE_TYPE_WIFI) {
			fill.Row(B_TRANSLATE("Wi-Fi networks"), NULL,
				new BMessage(kMsgMobileWiFi), mk::B_ROW_CHEVRON);
		}

		fill.Header("");
		fill.Action(fView->IsUp() ? B_TRANSLATE("Disable interface")
			: B_TRANSLATE("Enable interface"),
			new BMessage(kMsgMobileToggle), fView->IsUp());
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgMobilePulse:
				Refresh();
				break;

			case kMsgMobileToggle:
				fView->Toggle();
				Refresh();
				break;

			case kMsgMobileWiFi:
				be_roster->Launch("application/x-vnd.Haiku-WiFi");
				break;

			case kMsgMobileAddOn:
			{
				BNetworkSettingsItem* item;
				if (message->FindPointer("item", (void**)&item) == B_OK
					&& Settings() != NULL) {
					Settings()->Push(AddOnKey(item,
						message->GetString("title", "")), this);
				}
				break;
			}

			default:
				BMobileKit::Settings::ModelPage::MessageReceived(message);
		}
	}

private:
	NetworkWindow*		fWindow;
	InterfaceListItem*	fItem;
	InterfaceView*		fView;
	mk::TableView*		fTable;
	BMessageRunner*		fRunner;
};


// #pragma mark - NetworkAddOnPage


/*!	An add-on's settings view (the IPv4 or IPv6 configuration, a service,
	DNS, the host name, VPN, dial-up) in a page. The view is the add-on's
	one object; the desktop takes it back when the window returns there.
*/
class NetworkAddOnPage : public BMobileKit::Settings::ModelPage {
public:
	NetworkAddOnPage(NetworkWindow* window, const BMessage& key,
		BNetworkSettingsItem* item)
		:
		BMobileKit::Settings::ModelPage(key.GetString("title", ""), key),
		fWindow(window),
		fItem(item),
		fView(item->View())
	{
		float inset = be_plain_font->Size();
		fHolder = new BGroupView(B_VERTICAL, 0);
		fHolder->GroupLayout()->SetInsets(inset, inset, inset, inset);
		BGroupView* scrolled = new BGroupView(B_VERTICAL, 0);
		scrolled->GroupLayout()->AddView(fHolder);
		scrolled->GroupLayout()->AddItem(BSpaceLayoutItem::CreateGlue());
		ContentLayout()->AddView(new BScrollView("add-on scroll", scrolled,
			0, false, true, B_NO_BORDER), 1);
		_Claim();
	}

	virtual ~NetworkAddOnPage()
	{
		_Release();
	}

	virtual void Refresh()
	{
		_Claim();
	}

	virtual void PresentationChanged(bool mobile)
	{
		if (mobile)
			_Claim();
		else
			_Release();
	}

private:
	void _Claim()
	{
		if (fView == NULL || fView->Parent() == fHolder)
			return;
		if (fView->Parent() != NULL)
			fView->RemoveSelf();
		fHolder->GroupLayout()->AddView(fView);
		fSizer.Apply(fView);
		// As tall as the view wants, not the whole page
		fHolder->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED,
			fHolder->PreferredSize().height));
	}

	void _Release()
	{
		// The view belongs to the add-on; the desktop shows it again
		fSizer.Restore();
		if (fView != NULL && fView->Parent() == fHolder)
			fView->RemoveSelf();
	}

	NetworkWindow*			fWindow;
	BNetworkSettingsItem*	fItem;
	BView*					fView;
	BGroupView*				fHolder;
	BMobileKit::Settings::TouchSizer		fSizer;
};


// #pragma mark - NetworkWindow


void
NetworkWindow::SetMobileView(bool mobile)
{
	fMobile->Set(mobile, [this]() {
		fMobileView = new BMobileKit::Settings::ModelNavigator(BMessage(kPageRoot),
			[this](const BMessage& key) { return _MakeMobilePage(key); });
		return fMobileView;
	});

	if (mobile) {
		fShowReplicantCheckBox->SetValue(_IsReplicantInstalled());
		_RefreshMobile();
	} else {
		// Give the desktop back the view of its selected item
		BListItem* listItem = fListView->FullListItemAt(
			fListView->FullListCurrentSelection());
		if (listItem != NULL)
			_SelectItem(listItem);
	}
}


BMobileKit::Settings::ModelPage*
NetworkWindow::_MakeMobilePage(const BMessage& key)
{
	switch (key.what) {
		case kPageRoot:
			return new NetworkRootPage(this);

		case kPageInterface:
		{
			ItemMap::const_iterator found = fInterfaceItemMap.find(
				key.GetString("name", ""));
			if (found == fInterfaceItemMap.end())
				return NULL;
			InterfaceListItem* item = dynamic_cast<InterfaceListItem*>(
				found->second);
			if (item == NULL)
				return NULL;
			return new NetworkInterfacePage(this, key, item);
		}

		case kPageAddOn:
		{
			BNetworkSettingsItem* item;
			if (key.FindPointer("item", (void**)&item) != B_OK)
				return NULL;
			// Only items the window knows
			SettingsMap::const_iterator iterator = fSettingsMap.begin();
			for (; iterator != fSettingsMap.end(); iterator++) {
				if (iterator->second == item)
					break;
			}
			if (iterator == fSettingsMap.end() || item->View() == NULL)
				return NULL;
			return new NetworkAddOnPage(this, key, item);
		}
	}
	return NULL;
}


bool
NetworkWindow::_MobileMessageReceived(BMessage* message)
{
	if (message->what != BMobileKit::B_MOBILE_VIEW_CHANGED)
		return false;
	SetMobileView(message->GetBool("mobile", false));
	return true;
}


void
NetworkWindow::_RefreshMobile()
{
	if (fMobileView == NULL || fMobile == NULL || !fMobile->IsMobile())
		return;
	// A tablet shows the first interface next to the list
	BMessage first;
	for (int32 i = 0; i < fListView->FullListCountItems(); i++) {
		InterfaceListItem* item = dynamic_cast<InterfaceListItem*>(
			fListView->FullListItemAt(i));
		if (item != NULL) {
			first.what = kPageInterface;
			first.AddString("name", item->Name());
			break;
		}
	}
	fMobileView->SetDefaultDetail(first);
	fMobileView->Refresh();
}
