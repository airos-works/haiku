/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


/*!	The touch presentation of the Bluetooth preferences, after the iPhone's
	Bluetooth page: a Bluetooth switch (the service), the adapter state,
	My devices with their connection state and a page each (connect,
	disconnect, forget), and the other devices nearby, which connect or pair
	when tapped. The window's own model, scanner and operations do the work;
	the rows are made from the desktop's device lists.
*/


#include "BluetoothWindow.h"

#include <Button.h>
#include <Catalog.h>
#include <CheckBox.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <PopUpMenu.h>
#include <StringView.h>
#include <TextView.h>

#include <bluetooth/RemoteDevice.h>

#include "DeviceIcons.h"
#include "DeviceListItem.h"
#include "defs.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "BluetoothMobile"


namespace mk = BMobileKit;


static const uint32 kPageRoot = 'btRt';
static const uint32 kPageDevice = 'btDv';

static const uint32 kMsgMobileRefresh = 'btmR';
static const uint32 kMsgMobilePower = 'btmP';
static const uint32 kMsgMobileAdapter = 'btmA';
static const uint32 kMsgMobilePaired = 'btmD';
static const uint32 kMsgMobileNearby = 'btmN';
static const uint32 kMsgMobileUnnamed = 'btmU';
static const uint32 kMsgMobileConnect = 'btmC';
static const uint32 kMsgMobileDisconnect = 'btmX';
static const uint32 kMsgMobileForget = 'btmF';
static const uint32 kMsgMobileForgetConfirmed = 'btmf';

// The desktop's alert answer for Remove (BluetoothWindow.cpp)
static const uint32 kMsgRemoveConfirmed = 'rmCf';


static const char*
ConnectionText(int32 state)
{
	switch (state) {
		case Bluetooth::RemoteDevice::CONNECTED:
			return B_TRANSLATE("Connected");
		case Bluetooth::RemoteDevice::CONNECTING:
			return B_TRANSLATE("Connecting" B_UTF8_ELLIPSIS);
		default:
			return B_TRANSLATE("Not connected");
	}
}


static void
SetDeviceIcon(mk::TableRow* row, device_kind kind)
{
	const BBitmap* icon = DeviceIcon(kind,
		ceilf(mk::TargetSize() * 0.6f));
	if (icon != NULL)
		row->SetIcon(icon);
}


// #pragma mark - BluetoothRootPage


class BluetoothRootPage : public BMobileKit::Settings::ModelPage {
public:
	BluetoothRootPage(BluetoothWindow* window)
		:
		BMobileKit::Settings::ModelPage(B_TRANSLATE_SYSTEM_NAME("Bluetooth"), BMessage(kPageRoot)),
		fWindow(window)
	{
		fTable = AddTable();
	}

	virtual void Refresh()
	{
		BluetoothWindow* w = fWindow;
		BMobileKit::Settings::TableRefill fill(fTable);

		fill.Switch(B_TRANSLATE("Bluetooth"), w->fServerRunning,
			new BMessage(kMsgMobilePower));

		// The desktop's header says what is going on with the adapter
		const BluetoothWindow::Adapter* adapter = w->_CurrentAdapter();
		if (adapter == NULL || !w->fServerRunning) {
			BString text(w->fTitleView->Text());
			if (w->fServerRunning && w->fSubtitleView->Text()[0] != '\0')
				text << "\n" << w->fSubtitleView->Text();
			else if (!w->fServerRunning) {
				text = B_TRANSLATE("Turn on Bluetooth to use Bluetooth "
					"devices.");
			}
			fill.Note(text.String());
			if (w->fServerRunning && w->fServiceButton->Message() != NULL
				&& !w->fServiceButton->IsHidden(w->fServiceButton)) {
				fill.Action(w->fServiceButton->Label(),
					new BMessage(*w->fServiceButton->Message()));
			}
		} else {
			BString text(B_TRANSLATE("Now discoverable as \"%name%\"."));
			text.ReplaceFirst("%name%", adapter->name.IsEmpty()
				? B_TRANSLATE("This computer") : adapter->name.String());
			fill.Note(text.String());
		}
		if (w->fAdapters.size() > 1 && adapter != NULL) {
			BString name(adapter->name);
			if (name.IsEmpty())
				name = AddressString(adapter->address);
			fill.Value(B_TRANSLATE("Adapter"), name.String(),
				new BMessage(kMsgMobileAdapter), mk::B_ROW_CHEVRON);
		}

		// What the desktop's status area reports (a failed connection ...)
		if (!w->fStatusView->IsHidden(w->fStatusView)) {
			fill.Header(w->fStatusTitle->Text());
			if (w->fStatusText->TextLength() > 0)
				fill.Note(w->fStatusText->Text());
			if (!w->fShowLogButton->IsHidden(w->fShowLogButton))
				fill.Action(B_TRANSLATE("Show log"), new BMessage(kMsgShowLog));
			if (w->fDismissButton->IsEnabled()) {
				fill.Action(B_TRANSLATE("OK"),
					new BMessage(kMsgDismissStatus));
			}
		}

		if (!w->fServerRunning)
			return;

		fill.Header(B_TRANSLATE("My devices"));
		if (w->fPairedList->CountItems() == 0)
			fill.Note(B_TRANSLATE("No paired devices"));
		for (int32 i = 0; i < w->fPairedList->CountItems(); i++) {
			DeviceItem* item = (DeviceItem*)w->fPairedList->ItemAt(i);
			std::map<device_key, PairedDevice*>::iterator found
				= w->fPaired.find(item->Key());
			if (found == w->fPaired.end())
				continue;
			PairedDevice* device = found->second;
			BMessage* message = new BMessage(kMsgMobilePaired);
			message->AddUInt64("key", device->key);
			const char* state = device->isLE ? B_TRANSLATE("Paired")
				: ConnectionText(device->connectionState);
			if (w->fOperation != BluetoothWindow::OPERATION_NONE
				&& w->fOperationKey == device->key)
				state = B_TRANSLATE("Connecting" B_UTF8_ELLIPSIS);
			BMobileKit::TableRow* row = fill.Value(device->Name().String(), state,
				message,
				mk::B_ROW_CHEVRON);
			SetDeviceIcon(row, device->Kind());
		}

		if (w->_CurrentAdapter() == NULL) {
			// Nothing nearby can be found without an adapter
			_AddAdvanced(fill);
			return;
		}

		BString nearby(B_TRANSLATE("Other devices"));
		BString scanning(w->fScanner->StatusText());
		if (!scanning.IsEmpty())
			nearby << "  " << scanning;
		fill.Header(nearby.String());
		int32 shown = 0;
		for (int32 i = 0; i < w->fNearbyList->CountItems(); i++) {
			DeviceItem* item = (DeviceItem*)w->fNearbyList->ItemAt(i);
			std::map<device_key, NearbyDevice*>::iterator found
				= w->fNearby.find(item->Key());
			if (found == w->fNearby.end())
				continue;
			NearbyDevice* device = found->second;
			BMessage* message = new BMessage(kMsgMobileNearby);
			message->AddUInt64("key", device->key);
			BString detail(KindLabel(device->Kind()));
			bool operation = w->fOperation != BluetoothWindow::OPERATION_NONE
				&& w->fOperationKey == device->key;
			if (operation)
				detail = w->_OperationProgressText();
			else if (!device->IsSupported())
				detail << " · " << B_TRANSLATE("Not supported");
			else if (device->InPairingMode())
				detail << " · " << B_TRANSLATE("Pairing mode");
			mk::TableRow* row = fill.Row(device->Name().String(),
				detail.String(),
				device->CanConnect() ? message : NULL);
			if (!device->CanConnect())
				delete message;
			SetDeviceIcon(row, device->Kind());
			shown++;
		}
		if (shown == 0) {
			if (w->fScanner->IsSearching())
				fill.Note(B_TRANSLATE("Looking for devices" B_UTF8_ELLIPSIS));
			else
				fill.Note(B_TRANSLATE("No devices found"));
		}
		fill.Switch(B_TRANSLATE("Show unnamed devices"),
			w->fShowUnnamed->Value() == B_CONTROL_ON,
			new BMessage(kMsgMobileUnnamed));
		fill.Note(B_TRANSLATE("To pair a device, put it in pairing mode and "
			"tap it in this list."));
		_AddAdvanced(fill);
	}

	void _AddAdvanced(BMobileKit::Settings::TableRefill& fill)
	{
		fill.Header("");
		fill.Row(B_TRANSLATE("Advanced settings"), NULL,
			new BMessage(kMsgShowAdvanced), mk::B_ROW_CHEVRON);
	}

	virtual void MessageReceived(BMessage* message)
	{
		BluetoothWindow* w = fWindow;
		switch (message->what) {
			case kMsgMobilePower:
				w->PostMessage(w->fServerRunning
					? kMsgStopServices : kMsgStartServices);
				break;

			case kMsgMobileAdapter:
			{
				mk::ActionSheet* sheet = new mk::ActionSheet(w,
					B_TRANSLATE("Adapter"));
				for (int32 i = 0; i < w->fAdapterMenu->CountItems(); i++) {
					BMenuItem* item = w->fAdapterMenu->ItemAt(i);
					if (item->Message() != NULL)
						sheet->AddAction(item->Label(), *item->Message());
				}
				sheet->Open();
				break;
			}

			case kMsgMobilePaired:
				if (Settings() != NULL) {
					BMessage key(kPageDevice);
					key.AddUInt64("key", message->GetUInt64("key", 0));
					Settings()->Push(key, this);
				}
				break;

			case kMsgMobileNearby:
				if (w->_SelectDevice(w->fNearbyList,
						message->GetUInt64("key", 0)))
					w->PostMessage(kMsgConnectNearby);
				break;

			case kMsgMobileUnnamed:
				w->fShowUnnamed->SetValue(
					w->fShowUnnamed->Value() == B_CONTROL_ON
						? B_CONTROL_OFF : B_CONTROL_ON);
				w->PostMessage(kMsgShowUnnamed);
				break;

			case kMsgRefresh:
			case kMsgRestartServices:
			case kMsgStartServices:
			case kMsgShowLog:
			case kMsgDismissStatus:
			case kMsgShowAdvanced:
				w->PostMessage(message);
				break;

			default:
				BMobileKit::Settings::ModelPage::MessageReceived(message);
		}
	}

private:
	BluetoothWindow*	fWindow;
	mk::TableView*		fTable;
};


// #pragma mark - BluetoothDevicePage


class BluetoothDevicePage : public BMobileKit::Settings::ModelPage {
public:
	BluetoothDevicePage(BluetoothWindow* window, const BMessage& key,
		device_key device)
		:
		BMobileKit::Settings::ModelPage("", key),
		fWindow(window),
		fKey(device)
	{
		fTable = AddTable();
	}

	virtual void Refresh()
	{
		BluetoothWindow* w = fWindow;
		std::map<device_key, PairedDevice*>::iterator found
			= w->fPaired.find(fKey);
		if (found == w->fPaired.end())
			return;
		PairedDevice* device = found->second;
		SetTitle(device->Name().String());

		BMobileKit::Settings::TableRefill fill(fTable);
		fill.Header("");
		fill.Value(B_TRANSLATE("Type"), KindLabel(device->Kind()));
		fill.Value(B_TRANSLATE("Address"),
			AddressString(device->address).String());
		if (device->isLE) {
			fill.Value(B_TRANSLATE("Connection"), device->leMouse
				? B_TRANSLATE("Connects automatically")
				: B_TRANSLATE("Low Energy"));
		} else {
			fill.Value(B_TRANSLATE("Status"),
				ConnectionText(device->connectionState));
		}
		bool operation = w->fOperation != BluetoothWindow::OPERATION_NONE
			&& w->fOperationKey == device->key;
		if (operation)
			fill.Note(w->_OperationProgressText().String());

		bool usable = w->fServerRunning && w->_CurrentAdapter() != NULL;
		if (!device->isLE && usable) {
			fill.Header("");
			if (device->connectionState
					== Bluetooth::RemoteDevice::DISCONNECTED) {
				if (w->fOperation == BluetoothWindow::OPERATION_NONE) {
					fill.Action(B_TRANSLATE("Connect"),
						new BMessage(kMsgMobileConnect));
				}
			} else {
				fill.Action(B_TRANSLATE("Disconnect"),
					new BMessage(kMsgMobileDisconnect));
			}
		}

		if (!operation) {
			fill.Header("");
			fill.Action(B_TRANSLATE("Forget this device"),
				new BMessage(kMsgMobileForget), true);
			if (device->isLE && device->leMouse) {
				fill.Note(B_TRANSLATE("The mouse stops working here until it "
					"is paired again."));
			}
		}
	}

	virtual void MessageReceived(BMessage* message)
	{
		BluetoothWindow* w = fWindow;
		switch (message->what) {
			case kMsgMobileConnect:
				if (w->_SelectDevice(w->fPairedList, fKey))
					w->PostMessage(kMsgConnectPaired);
				break;

			case kMsgMobileDisconnect:
				if (w->_SelectDevice(w->fPairedList, fKey))
					w->PostMessage(kMsgDisconnectPaired);
				break;

			case kMsgMobileForget:
			{
				std::map<device_key, PairedDevice*>::iterator found
					= w->fPaired.find(fKey);
				if (found == w->fPaired.end())
					break;
				BString title(B_TRANSLATE("Forget \"%name%\"? It has to be "
					"paired again before it can connect to this computer."));
				title.ReplaceFirst("%name%", found->second->Name());
				mk::ActionSheet* sheet = new mk::ActionSheet(w, title);
				BMessage confirmed(kMsgMobileForgetConfirmed);
				confirmed.AddUInt64("key", fKey);
				sheet->AddAction(B_TRANSLATE("Forget device"), confirmed,
					mk::B_ACTION_DESTRUCTIVE);
				sheet->Open();
				break;
			}

			default:
				BMobileKit::Settings::ModelPage::MessageReceived(message);
		}
	}

private:
	BluetoothWindow*	fWindow;
	device_key			fKey;
	mk::TableView*		fTable;
};


// #pragma mark - BluetoothWindow


void
BluetoothWindow::SetMobileView(bool mobile)
{
	fMobile->Set(mobile, [this]() {
		fMobileView = new BMobileKit::Settings::ModelNavigator(BMessage(kPageRoot),
			[this](const BMessage& key) { return _MakeMobilePage(key); });
		// One page is the panel: no master and detail columns
		fMobileView->SetSplit(false);
		return fMobileView;
	});
	_RefreshMobile();
}


BMobileKit::Settings::ModelPage*
BluetoothWindow::_MakeMobilePage(const BMessage& key)
{
	switch (key.what) {
		case kPageRoot:
			return new BluetoothRootPage(this);

		case kPageDevice:
		{
			device_key device = key.GetUInt64("key", 0);
			if (fPaired.find(device) == fPaired.end())
				return NULL;
			return new BluetoothDevicePage(this, key, device);
		}
	}
	return NULL;
}


bool
BluetoothWindow::_MobileMessageReceived(BMessage* message)
{
	switch (message->what) {
		case BMobileKit::B_MOBILE_VIEW_CHANGED:
			SetMobileView(message->GetBool("mobile", false));
			return true;

		case kMsgMobileRefresh:
			fMobileRefreshPending = false;
			if (fMobileView == NULL || !fMobile->IsMobile())
				return true;
			// Close the pages of devices that were forgotten
			fMobileView->PopWhile([this](const BMessage& key) {
				return key.what == kPageDevice
					&& fPaired.find(key.GetUInt64("key", 0)) == fPaired.end();
			});
			fMobileView->Refresh();
			return true;

		case kMsgMobileForgetConfirmed:
		{
			// The desktop's Remove alert answers with the second button
			BMessage confirmed(kMsgRemoveConfirmed);
			confirmed.AddInt32("which", 1);
			confirmed.AddUInt64("key", message->GetUInt64("key", 0));
			PostMessage(&confirmed);
			return true;
		}
	}
	return false;
}


/*!	The model changes in many small steps while scanning; the pages are
	filled again once for all those that are queued.
*/
void
BluetoothWindow::_RefreshMobile()
{
	if (fMobile == NULL || fMobileView == NULL || !fMobile->IsMobile()
		|| fMobileRefreshPending)
		return;
	fMobileRefreshPending = true;
	PostMessage(kMsgMobileRefresh);
}


bool
BluetoothWindow::_SelectDevice(DeviceListView* list, device_key key)
{
	for (int32 i = 0; i < list->CountItems(); i++) {
		DeviceItem* item = (DeviceItem*)list->ItemAt(i);
		if (item->Key() == key) {
			list->Select(i);
			return true;
		}
	}
	return false;
}
