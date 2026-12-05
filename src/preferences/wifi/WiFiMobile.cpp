/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


/*!	The touch presentation of the WiFi preferences: the Wi-Fi switch and
	the networks in range with their lock and signal, as in the Settings of
	the early iPhone; a page per network (its connection, Join, Disconnect,
	Forget), a password page and a page to join a hidden network.
	Everything goes through the same WiFiController requests and window
	methods as the desktop controls.
*/


#include "WiFiWindow.h"

#include <Button.h>
#include <Catalog.h>
#include <CheckBox.h>
#include <MenuItem.h>
#include <PopUpMenu.h>
#include <StringView.h>
#include <TextControl.h>

#include <MobileKit.h>

#include "NetworkListView.h"
#include "WiFiGlyphs.h"
#include "../../shared/net/WirelessNetworkList.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "WiFiMobile"

#define QUOTED_NAME B_UTF8_OPEN_QUOTE "%name%" B_UTF8_CLOSE_QUOTE


namespace mk = BMobileKit;


// Page keys
static const uint32 kPageRoot = 'wpRt';
static const uint32 kPageNetwork = 'wpNw';
static const uint32 kPagePassword = 'wpPw';
static const uint32 kPageJoinOther = 'wpJo';

// Mobile requests (sent to the page, handled with the window's methods)
static const uint32 kMsgMobilePower = 'wmPw';
static const uint32 kMsgMobileAdapter = 'wmAd';
static const uint32 kMsgMobileNetwork = 'wmNw';
static const uint32 kMsgMobileDetails = 'wmDt';
static const uint32 kMsgMobileJoin = 'wmJn';
static const uint32 kMsgMobileDisconnect = 'wmDc';
static const uint32 kMsgMobileForget = 'wmFg';
static const uint32 kMsgMobileOther = 'wmOt';
static const uint32 kMsgMobileNetworkPrefs = 'wmNp';
static const uint32 kMsgMobilePasswordJoin = 'wmPj';
static const uint32 kMsgMobileShowPassword = 'wmSp';
static const uint32 kMsgMobileOtherChanged = 'wmOc';
static const uint32 kMsgMobileOtherJoin = 'wmOj';

// The same requests as the desktop window (WiFiWindow.cpp)
static const uint32 kMsgPower = 'wpow';
static const uint32 kMsgDevice = 'wdev';
static const uint32 kMsgDisconnect = 'wdis';
static const uint32 kMsgAdvanced = 'wadv';
static const uint32 kMsgPromptCancel = 'wpcn';


static BString
StateText(const WiFiState& state)
{
	switch (state.state) {
		case WIFI_STATE_CONNECTING:
			return B_TRANSLATE("Connecting" B_UTF8_ELLIPSIS);
		case WIFI_STATE_OBTAINING_ADDRESS:
			return B_TRANSLATE("Obtaining an IP address" B_UTF8_ELLIPSIS);
		case WIFI_STATE_NO_INTERNET:
			return B_TRANSLATE("Connected, no Internet");
		case WIFI_STATE_CONNECTED:
			return B_TRANSLATE("Connected");
	}
	return "";
}


static bool
IsCurrent(const WiFiState& state, const char* name)
{
	return state.state >= WIFI_STATE_CONNECTING && state.current == name;
}


// #pragma mark - WiFiNetworkRow


/*!	A network in the list: a check mark before the joined one, its name,
	and on the right a lock when it is secured, its signal and a chevron to
	its page.
*/
class WiFiNetworkRow : public mk::TableRow {
public:
	WiFiNetworkRow(const WiFiNetworkInfo& info, bool current,
		const char* detail, BMessage* message)
		:
		mk::TableRow(info.name, detail, message),
		fInfo(info),
		fCurrent(current)
	{
	}

	static float CheckWidth()
	{
		float size = be_plain_font->Size();
		return ceilf(size * 2.2f);
	}

	static float AccessoryWidth()
	{
		float size = be_plain_font->Size();
		return ceilf(size * (1 + 1.1f + 0.7f + 1.5f + 0.6f + 1.1f + 0.4f));
	}

	// Taps this far from the right edge open the network's page
	static float DetailsZone()
	{
		return mk::TargetSize() * 1.4f;
	}

	virtual void DrawItem(BView* owner, BRect frame, bool complete = false)
	{
		const mk::Skin& skin = mk::CurrentSkin();
		float size = be_plain_font->Size();
		BRect inner(frame);
		inner.left += CheckWidth();
		inner.right -= AccessoryWidth() - size;
			// TableRow keeps a margin of one size on the right itself
		mk::TableRow::DrawItem(owner, inner, complete);

		rgb_color background = ui_color(B_LIST_BACKGROUND_COLOR);
		rgb_color text = ui_color(B_LIST_ITEM_TEXT_COLOR);
		bool selected = IsSelected();
		owner->PushState();
		BRect left(frame.left, frame.top, inner.left - 1, frame.bottom);
		BRect right(inner.right + 1, frame.top, frame.right, frame.bottom);
		if (selected) {
			mk::FillGradient(owner, left, skin.fillTop, skin.fillBottom);
			mk::FillGradient(owner, right, skin.fillTop, skin.fillBottom);
			text = make_color(255, 255, 255);
		} else {
			owner->SetHighColor(background);
			owner->FillRect(left);
			owner->FillRect(right);
		}
		owner->SetHighColor(mk::MixColors(background,
			ui_color(B_LIST_ITEM_TEXT_COLOR), 0.16f));
		owner->StrokeLine(BPoint(frame.left, frame.bottom),
			BPoint(inner.left, frame.bottom));
		owner->StrokeLine(BPoint(inner.right, frame.bottom),
			BPoint(frame.right, frame.bottom));

		float middle = floorf((frame.top + frame.bottom) / 2);
		if (fCurrent) {
			float glyph = ceilf(size * 1.3f);
			BRect check(frame.left + size * 0.6f, middle - glyph / 2,
				frame.left + size * 0.6f + glyph, middle + glyph / 2);
			mk::DrawGlyph(owner, mk::B_GLYPH_CHECK, check,
				selected ? text : skin.displayActive);
		}

		float x = frame.right - size;
		float glyph = ceilf(size * 1.1f);
		BRect chevron(x - glyph, middle - glyph / 2, x, middle + glyph / 2);
		mk::DrawGlyph(owner, mk::B_GLYPH_CHEVRON, chevron,
			selected ? text : mk::MixColors(background, text, 0.45f));
		x = chevron.left - size * 0.7f;

		float barsWidth = ceilf(size * 1.5f);
		float barsHeight = ceilf(size * 1.15f);
		BRect bars(x - barsWidth, middle - barsHeight / 2, x,
			middle + barsHeight / 2);
		rgb_color barColor = selected ? text
			: mk::MixColors(background, text, 0.8f);
		DrawWiFiSignalBars(owner, bars, fInfo.inRange ? fInfo.bars : 0,
			barColor, selected ? skin.fillBottom : background,
			fInfo.inRange ? SIGNAL_GLYPH_NORMAL : SIGNAL_GLYPH_OFF);
		x = bars.left - size * 0.6f;

		if (fInfo.secured) {
			BRect lock(x - glyph, middle - glyph / 2, x, middle + glyph / 2);
			mk::DrawGlyph(owner, mk::B_GLYPH_LOCK, lock, barColor);
		}
		owner->PopState();
	}

private:
	WiFiNetworkInfo	fInfo;
	bool			fCurrent;
};


/*!	Remembers where the finger came down, so that a tap on a network's
	chevron opens its page instead of joining it.
*/
class WiFiTableView : public mk::TableView {
public:
	WiFiTableView()
		:
		mk::TableView("networks")
	{
	}

	virtual void MouseDown(BPoint where)
	{
		fLastDown = where;
		mk::TableView::MouseDown(where);
	}

	bool LastDownOnDetails() const
	{
		return fLastDown.x >= Bounds().right - WiFiNetworkRow::DetailsZone();
	}

private:
	BPoint	fLastDown;
};


// #pragma mark - WiFiRootPage


class WiFiRootPage : public BMobileKit::Settings::ModelPage {
public:
	WiFiRootPage(WiFiWindow* window)
		:
		BMobileKit::Settings::ModelPage(B_TRANSLATE_SYSTEM_NAME("WiFi"), BMessage(kPageRoot)),
		fWindow(window)
	{
		SetTitle(B_TRANSLATE("Wi-Fi"));
		fTable = AddTable(new WiFiTableView());
		fTable->SetEmptyText(B_TRANSLATE("Looking for Wi-Fi adapters"
			B_UTF8_ELLIPSIS));
	}

	virtual void Refresh()
	{
		const WiFiState& state = fWindow->fState;
		BMobileKit::Settings::TableRefill fill(fTable);
		if (!fWindow->fHasState) {
			if (fWindow->fController == NULL)
				fill.Note(fWindow->fMessageView->Text(), true);
			return;
		}

		bool available = state.state != WIFI_STATE_NO_ADAPTER;
		bool on = available && state.state != WIFI_STATE_OFF;

		fill.Switch(B_TRANSLATE("Wi-Fi"), on,
			available ? new BMessage(kMsgMobilePower) : NULL);
		if (!available) {
			fill.Note(B_TRANSLATE("No Wi-Fi adapter found.\n"
				"Connect a supported Wi-Fi adapter, or use a wired "
				"connection."));
			fill.Row(B_TRANSLATE("Network preferences"), NULL,
				new BMessage(kMsgMobileNetworkPrefs), mk::B_ROW_CHEVRON);
			_AddMessage(fill);
			return;
		}

		if (state.devices.size() > 1) {
			fill.Value(B_TRANSLATE("Adapter"), state.device,
				new BMessage(kMsgMobileAdapter), mk::B_ROW_CHEVRON);
		}

		if (!on) {
			fill.Note(B_TRANSLATE("Turn Wi-Fi on to see nearby networks."));
		} else {
			BString header(B_TRANSLATE("Choose a network"));
			if (state.scanning)
				header << "  " << B_TRANSLATE("Scanning" B_UTF8_ELLIPSIS);
			fill.Header(header);

			// The joined network first, then the others in range by signal
			const WiFiNetworkInfo* current = state.FindNetwork(state.current);
			if (current != NULL && IsCurrent(state, state.current))
				_AddNetwork(fill, *current);
			int32 count = 0;
			for (size_t i = 0; i < state.networks.size(); i++) {
				const WiFiNetworkInfo& info = state.networks[i];
				if (!info.inRange || &info == current)
					continue;
				_AddNetwork(fill, info);
				count++;
			}
			if (count == 0 && current == NULL) {
				fill.Note(state.scanning
					? B_TRANSLATE("Looking for networks" B_UTF8_ELLIPSIS)
					: B_TRANSLATE("No networks found."));
			}
			fill.Row(B_TRANSLATE("Other" B_UTF8_ELLIPSIS),
				NULL, new BMessage(kMsgMobileOther), mk::B_ROW_CHEVRON);
		}
		_AddMessage(fill);

		// Saved networks that are not in range
		bool header = false;
		for (size_t i = 0; i < state.networks.size(); i++) {
			const WiFiNetworkInfo& info = state.networks[i];
			if (!info.saved || (info.inRange && on))
				continue;
			if (!header) {
				fill.Header(B_TRANSLATE("Known networks"));
				header = true;
			}
			_AddNetwork(fill, info);
		}

		fill.Header(B_TRANSLATE("More"));
		fill.Row(B_TRANSLATE("Network preferences"), NULL,
			new BMessage(kMsgMobileNetworkPrefs), mk::B_ROW_CHEVRON);
		if (!state.netServerRunning) {
			fill.Note(B_TRANSLATE("The network service is not responding; "
				"saved networks are unavailable."), true);
		}
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgMobilePower:
			{
				BCheckBox* power = fWindow->fPowerCheck;
				if (!power->IsEnabled())
					break;
				power->SetValue(power->Value() == B_CONTROL_ON
					? B_CONTROL_OFF : B_CONTROL_ON);
				fWindow->PostMessage(kMsgPower);
				break;
			}

			case kMsgMobileAdapter:
			{
				const WiFiState& state = fWindow->fState;
				mk::ActionSheet* sheet = new mk::ActionSheet(fWindow,
					B_TRANSLATE("Wi-Fi adapter"));
				for (size_t i = 0; i < state.devices.size(); i++) {
					BMessage select(kMsgDevice);
					select.AddString("device", state.devices[i]);
					BString label(state.devices[i]);
					if (state.devices[i] == state.device)
						label << "  " B_UTF8_BULLET;
					sheet->AddAction(label, select);
				}
				sheet->Open();
				break;
			}

			case kMsgMobileNetwork:
			{
				const char* name = message->GetString("name", NULL);
				if (name == NULL)
					break;
				const WiFiState& state = fWindow->fState;
				const WiFiNetworkInfo* info = state.FindNetwork(name);
				if (dynamic_cast<WiFiTableView*>(fTable)->LastDownOnDetails()
					|| IsCurrent(state, name) || info == NULL
					|| !info->inRange) {
					_OpenNetwork(name);
				} else
					fWindow->_MobileJoin(name);
				break;
			}

			case kMsgMobileOther:
				if (Settings() != NULL)
					Settings()->Push(BMessage(kPageJoinOther), this);
				break;

			case kMsgMobileNetworkPrefs:
				fWindow->PostMessage(kMsgAdvanced);
				break;

			default:
				BMobileKit::Settings::ModelPage::MessageReceived(message);
		}
	}

private:
	void _AddNetwork(BMobileKit::Settings::TableRefill& fill, const WiFiNetworkInfo& info)
	{
		const WiFiState& state = fWindow->fState;
		bool current = IsCurrent(state, info.name);
		BString detail;
		if (current)
			detail = StateText(state);
		else if (fWindow->fJoiningName == info.name)
			detail = B_TRANSLATE("Connecting" B_UTF8_ELLIPSIS);
		else if (!info.inRange)
			detail = B_TRANSLATE("Not in range");
		else if (info.saved)
			detail = B_TRANSLATE("Saved");
		BMessage* message = new BMessage(kMsgMobileNetwork);
		message->AddString("name", info.name);
		fill.Add(new WiFiNetworkRow(info, current, detail, message));
	}

	void _AddMessage(BMobileKit::Settings::TableRefill& fill)
	{
		const char* text = fWindow->fMessageView->Text();
		if (text != NULL && text[0] != '\0'
			&& !(fWindow->fShowingNetServerError
				&& !fWindow->fState.netServerRunning)) {
			fill.Note(text, fWindow->fMessageIsError);
		}
	}

	void _OpenNetwork(const char* name)
	{
		if (Settings() == NULL)
			return;
		BMessage key(kPageNetwork);
		key.AddString("name", name);
		Settings()->Push(key, this);
	}

	WiFiWindow*		fWindow;
	mk::TableView*	fTable;
};


// #pragma mark - WiFiNetworkPage


class WiFiNetworkPage : public BMobileKit::Settings::ModelPage {
public:
	WiFiNetworkPage(WiFiWindow* window, const BMessage& key)
		:
		BMobileKit::Settings::ModelPage(key.GetString("name", ""), key),
		fWindow(window),
		fName(key.GetString("name", ""))
	{
		fTable = AddTable();
	}

	virtual void Refresh()
	{
		const WiFiState& state = fWindow->fState;
		const WiFiNetworkInfo* info = state.FindNetwork(fName);
		bool current = IsCurrent(state, fName);
		bool on = state.state != WIFI_STATE_NO_ADAPTER
			&& state.state != WIFI_STATE_OFF;

		BMobileKit::Settings::TableRefill fill(fTable);
		if (info == NULL && !current) {
			fill.Note(B_TRANSLATE("This network is no longer in range or "
				"saved."));
			return;
		}

		BString value;
		if (current) {
			const WiFiLinkDetails& link = state.link;
			fill.Header(B_TRANSLATE("Connection"));
			fill.Value(B_TRANSLATE("Status"), StateText(state));
			if (!state.address.IsEmpty())
				fill.Value(B_TRANSLATE("IP address"), state.address);
			if (!link.router.IsEmpty())
				fill.Value(B_TRANSLATE("Router"), link.router);
			if (link.channel > 0) {
				value = "";
				value << link.channel;
				if (link.frequency > 0)
					value << " (" << link.frequency << " MHz)";
				fill.Value(B_TRANSLATE("Channel"), value);
			}
			if (link.txKbps > 0) {
				value = "";
				value << (link.txKbps + 500) / 1000 << " Mbit/s";
				fill.Value(B_TRANSLATE("Transmit rate"), value);
			}
			if (!link.phyMode.IsEmpty())
				fill.Value(B_TRANSLATE("Mode"), link.phyMode);
			if (!link.bssid.IsEmpty())
				fill.Value(B_TRANSLATE("BSSID"), link.bssid);
		}

		if (info != NULL) {
			fill.Header(B_TRANSLATE("Network"));
			fill.Value(B_TRANSLATE("Security"), info->secured
				? WirelessAuthenticationLabel(info->authentication, true)
				: B_TRANSLATE("Open"));
			if (info->inRange) {
				value = "";
				value << info->percent << "% (" << info->dBm << " dBm)";
				fill.Value(B_TRANSLATE("Signal"), value);
				if (info->accessPoints > 1) {
					value = "";
					value << info->accessPoints;
					fill.Value(B_TRANSLATE("Access points"), value);
				}
			} else
				fill.Value(B_TRANSLATE("Signal"), B_TRANSLATE("Not in range"));
			if (info->saved) {
				fill.Note(B_TRANSLATE("This network is saved and joined "
					"automatically."));
			}
		}

		fill.Header("");
		if (current) {
			fill.Action(B_TRANSLATE("Disconnect"),
				new BMessage(kMsgMobileDisconnect));
		} else if (info != NULL && info->inRange && on) {
			fill.Action(fWindow->fJoiningName == fName
					? B_TRANSLATE("Connecting" B_UTF8_ELLIPSIS)
					: B_TRANSLATE("Join this network"),
				new BMessage(kMsgMobileJoin));
		}
		if (info != NULL && info->saved) {
			fill.Action(B_TRANSLATE("Forget this network"),
				new BMessage(kMsgMobileForget), true);
		}
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgMobileDisconnect:
				fWindow->PostMessage(kMsgDisconnect);
				break;
			case kMsgMobileJoin:
				fWindow->_MobileJoin(fName);
				break;
			case kMsgMobileForget:
				fWindow->_MobileForget(fName);
				break;
			default:
				BMobileKit::Settings::ModelPage::MessageReceived(message);
		}
	}

private:
	WiFiWindow*		fWindow;
	BString			fName;
	mk::TableView*	fTable;
};


// #pragma mark - WiFiPasswordPage


/*!	The desktop's password prompt as a page: what is typed here goes into
	the prompt's own controls and _JoinFromPrompt() joins as on the desktop.
*/
class WiFiPasswordPage : public BMobileKit::Settings::ModelPage {
public:
	WiFiPasswordPage(WiFiWindow* window, const BMessage& key)
		:
		BMobileKit::Settings::ModelPage(B_TRANSLATE("Enter password"), key),
		fWindow(window)
	{
		mk::MetalButton* join = new mk::MetalButton("join",
			B_TRANSLATE("Join"), new BMessage(kMsgMobilePasswordJoin));
		SetRightView(join);

		BMobileKit::FormView* form = AddForm();
		fLabel = form->AddHeading("");
		fPassword = form->AddControl(new BTextControl("password",
			B_TRANSLATE("Password:"), "",
			new BMessage(kMsgMobilePasswordJoin)));
		fPassword->TextView()->HideTyping(true);
		fShow = form->AddSwitch(B_TRANSLATE("Show password"),
			new BMessage(kMsgMobileShowPassword));
		fRemember = form->AddSwitch(B_TRANSLATE("Remember this network"), NULL);
		fRemember->SetValue(fWindow->fRememberCheck->Value());
		form->AddSpace();
		fError = form->AddText("", true);
	}

	virtual ~WiFiPasswordPage()
	{
		fPassword->SetText("");
	}

	virtual void AttachedToWindow()
	{
		BMobileKit::Settings::ModelPage::AttachedToWindow();
		fPassword->SetTarget(this);
		fShow->SetTarget(this);
		fPassword->MakeFocus(true);
	}

	virtual void Refresh()
	{
		fLabel->SetText(fWindow->fPromptLabel->Text());
		fError->SetText(fWindow->fPromptError->Text());
		if (fError->Text()[0] != '\0' && Window() != NULL) {
			fPassword->MakeFocus(true);
			fPassword->TextView()->SelectAll();
		}
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgMobilePasswordJoin:
				fWindow->fPasswordControl->SetText(fPassword->Text());
				fWindow->fRememberCheck->SetValue(fRemember->Value());
				fWindow->_JoinFromPrompt();
				break;

			case kMsgMobileShowPassword:
			{
				BString text(fPassword->Text());
				fPassword->TextView()->HideTyping(
					fShow->Value() != B_CONTROL_ON);
				fPassword->SetText(text);
				text.SetTo('\0', text.Length());
				break;
			}

			case BMobileKit::Settings::kMsgMobilePageBack:
				// Back cancels the prompt as the desktop's Cancel does; that
				// closes this page
				fWindow->PostMessage(kMsgPromptCancel);
				break;

			default:
				BMobileKit::Settings::ModelPage::MessageReceived(message);
		}
	}

private:
	WiFiWindow*		fWindow;
	BStringView*	fLabel;
	BTextControl*	fPassword;
	BMobileKit::Switch*	fShow;
	BMobileKit::Switch*	fRemember;
	BStringView*	fError;
};


// #pragma mark - WiFiJoinOtherPage


/*!	Joins a network by name, typically one that hides its SSID, with the
	request the desktop's Join other network window sends.
*/
class WiFiJoinOtherPage : public BMobileKit::Settings::ModelPage {
public:
	WiFiJoinOtherPage(WiFiWindow* window, const BMessage& key)
		:
		BMobileKit::Settings::ModelPage(B_TRANSLATE("Other network"), key),
		fWindow(window)
	{
		fJoin = new mk::MetalButton("join", B_TRANSLATE("Join"),
			new BMessage(kMsgMobileOtherJoin));
		SetRightView(fJoin);

		BMobileKit::FormView* form = AddForm();
		form->AddHeading(B_TRANSLATE("Enter the name and security of the "
			"network."));
		fName = form->AddControl(new BTextControl("name",
			B_TRANSLATE("Name:"), "", NULL));
		fName->SetModificationMessage(new BMessage(kMsgMobileOtherChanged));
		fName->TextView()->SetMaxBytes(32);
		form->AddSpace();
		form->AddText(B_TRANSLATE("Security:"));
		fSecurity = new mk::SegmentedControl("security",
			new BMessage(kMsgMobileOtherChanged));
		fSecurity->AddSegment(B_TRANSLATE("None"));
		fSecurity->AddSegment(B_TRANSLATE("WEP"));
		fSecurity->AddSegment(B_TRANSLATE("WPA"));
		fSecurity->AddSegment(B_TRANSLATE("WPA2"));
		fSecurity->Select(3);
		form->AddControl(fSecurity);
		form->AddSpace();
		fPassword = form->AddControl(new BTextControl("password",
			B_TRANSLATE("Password:"), "",
			new BMessage(kMsgMobileOtherJoin)));
		fPassword->TextView()->HideTyping(true);
		fPassword->SetModificationMessage(
			new BMessage(kMsgMobileOtherChanged));
		fShow = form->AddSwitch(B_TRANSLATE("Show password"),
			new BMessage(kMsgMobileShowPassword));
		fRemember = form->AddSwitch(B_TRANSLATE("Remember this network"), NULL);
		fRemember->SetValue(B_CONTROL_ON);
	}

	virtual ~WiFiJoinOtherPage()
	{
		fPassword->SetText("");
	}

	virtual void AttachedToWindow()
	{
		BMobileKit::Settings::ModelPage::AttachedToWindow();
		fName->SetTarget(this);
		fSecurity->SetTarget(this);
		fPassword->SetTarget(this);
		fShow->SetTarget(this);
		_Update();
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgMobileOtherChanged:
				_Update();
				break;

			case kMsgMobileShowPassword:
			{
				BString text(fPassword->Text());
				fPassword->TextView()->HideTyping(
					fShow->Value() != B_CONTROL_ON);
				fPassword->SetText(text);
				text.SetTo('\0', text.Length());
				break;
			}

			case kMsgMobileOtherJoin:
			{
				if (!fJoin->IsEnabled())
					break;
				uint32 authentication = _Authentication();
				BMessage join(kMsgWiFiJoin);
				join.AddString("name", fName->Text());
				join.AddUInt32("authentication", authentication);
				if (authentication != B_NETWORK_AUTHENTICATION_NONE)
					join.AddString("password", fPassword->Text());
				join.AddBool("remember", fRemember->Value() == B_CONTROL_ON);
				join.AddBool("hidden", true);
				fWindow->fControllerMessenger.SendMessage(&join);
				join.MakeEmpty();
				fPassword->SetText("");
				mk::ShowToast(fWindow, B_TRANSLATE("Joining" B_UTF8_ELLIPSIS),
					mk::B_GLYPH_CHECK);
				if (Settings() != NULL) {
					Looper()->PostMessage(BMobileKit::Settings::kMsgMobilePageBack, this);
				}
				break;
			}

			default:
				BMobileKit::Settings::ModelPage::MessageReceived(message);
		}
	}

private:
	uint32 _Authentication() const
	{
		switch (fSecurity->Value()) {
			case 0:
				return B_NETWORK_AUTHENTICATION_NONE;
			case 1:
				return B_NETWORK_AUTHENTICATION_WEP;
			case 2:
				return B_NETWORK_AUTHENTICATION_WPA;
			default:
				return B_NETWORK_AUTHENTICATION_WPA2;
		}
	}

	void _Update()
	{
		uint32 authentication = _Authentication();
		bool secured = authentication != B_NETWORK_AUTHENTICATION_NONE;
		fPassword->SetEnabled(secured);
		fShow->SetEnabled(secured);
		size_t length = strlen(fPassword->Text());
		bool valid = !secured
			|| (authentication == B_NETWORK_AUTHENTICATION_WEP
				? length > 0 : length >= 8 && length <= 64);
		fJoin->SetEnabled(fName->Text()[0] != '\0' && valid);
	}

	WiFiWindow*					fWindow;
	mk::MetalButton*			fJoin;
	BTextControl*				fName;
	mk::SegmentedControl*		fSecurity;
	BTextControl*				fPassword;
	BMobileKit::Switch*			fShow;
	BMobileKit::Switch*			fRemember;
};


// #pragma mark - WiFiWindow


void
WiFiWindow::SetMobileView(bool mobile)
{
	fMobile->Set(mobile, [this]() {
		fMobileView = new BMobileKit::Settings::ModelNavigator(BMessage(kPageRoot),
			[this](const BMessage& key) { return _MakeMobilePage(key); });
		// One page is the panel: no master and detail columns
		fMobileView->SetSplit(false);
		return fMobileView;
	});
	if (mobile && !fPromptBox->IsHidden(fPromptBox))
		_MobilePromptShown();
}


BMobileKit::Settings::ModelPage*
WiFiWindow::_MakeMobilePage(const BMessage& key)
{
	switch (key.what) {
		case kPageRoot:
			return new WiFiRootPage(this);
		case kPageNetwork:
			return new WiFiNetworkPage(this, key);
		case kPagePassword:
			if (fPromptBox->IsHidden(fPromptBox))
				return NULL;
			return new WiFiPasswordPage(this, key);
		case kPageJoinOther:
			if (fState.state == WIFI_STATE_NO_ADAPTER)
				return NULL;
			return new WiFiJoinOtherPage(this, key);
	}
	return NULL;
}


bool
WiFiWindow::_MobileMessageReceived(BMessage* message)
{
	if (message->what != BMobileKit::B_MOBILE_VIEW_CHANGED)
		return false;
	SetMobileView(message->GetBool("mobile", false));
	return true;
}


void
WiFiWindow::_RefreshMobile()
{
	if (fMobileView != NULL && fMobile->IsMobile())
		fMobileView->Refresh();
}


void
WiFiWindow::_MobilePromptShown()
{
	if (fMobileView == NULL || !fMobile->IsMobile())
		return;
	BMobileKit::Settings::ModelPage* top = fMobileView->TopPage();
	if (top != NULL && top->Key().what == kPagePassword
		&& fPromptName == top->Key().GetString("name", "")) {
		top->Refresh();
		return;
	}
	fMobileView->PopWhile([](const BMessage& key) {
		return key.what == kPagePassword;
	});
	BMessage key(kPagePassword);
	key.AddString("name", fPromptName);
	fMobileView->Push(key);
}


void
WiFiWindow::_MobilePromptHidden()
{
	if (fMobileView == NULL)
		return;
	fMobileView->PopWhile([](const BMessage& key) {
		return key.what == kPagePassword;
	});
	_RefreshMobile();
}


void
WiFiWindow::_MobileJoin(const char* name)
{
	// Select the network as on the desktop and join it the desktop's way,
	// which asks for a password when one is needed
	fOtherList->DeselectAll();
	fKnownList->DeselectAll();
	if (!fOtherList->Select(name))
		fKnownList->Select(name);
	if (_SelectedNetwork() == NULL)
		return;
	_JoinSelected();
	_RefreshMobile();
}


void
WiFiWindow::_MobileForget(const char* name)
{
	fOtherList->DeselectAll();
	fKnownList->DeselectAll();
	if (fKnownList->Select(name))
		_Forget();
}
