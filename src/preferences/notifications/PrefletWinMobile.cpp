/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */

/*	The touch layout of the Notifications preferences, for air/OS Mobile:
	a settings list with the general settings (on or
	off, how long a notification stays, how wide it is, where it appears),
	a list of applications with delivery preferences for each,
	Add and Edit to remove, and Revert and Defaults. Every row changes the
	desktop view's controls, which save as they do on the desktop.
*/


#include "PrefletWin.h"

#include <Button.h>
#include <Catalog.h>
#include <Menu.h>
#include <MenuItem.h>
#include <StringFormat.h>

#include <notification/AppUsage.h>
#include <notification/Notifications.h>

#include <algorithm>
#include <vector>

#include "GeneralView.h"
#include "NotificationsConstants.h"
#include "NotificationsView.h"
#include "PrefletView.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "PrefletWinMobile"


using namespace BMobileKit::Settings;


static const uint32 kMobileEnable = 'mnEn';
static const uint32 kMobileOpen = 'mnOp';		// "page", "title"
static const uint32 kMobileTimeout = 'mnTm';	// "value"
static const uint32 kMobileWidth = 'mnWd';		// "value"
static const uint32 kMobilePosition = 'mnPs';	// "value"
static const uint32 kMobileAllow = 'mnAl';
static const uint32 kMobileBanner = 'mnBa';
static const uint32 kMobileSound = 'mnSo';
static const uint32 kMobilePreview = 'mnPv';
static const uint32 kMobilePersistent = 'mnKe';
static const uint32 kMobilePause = 'mnHr';
static const uint32 kMobileQuiet = 'mnDn';
static const uint32 kMobileRemove = 'mnRm';		// "signature"
static const uint32 kMobileAdd = 'mnAd';
static const uint32 kMobileEdit = 'mnEd';

static const int32 kTimeouts[] = { 3, 5, 10, 15, 20, 30 };


static BString
timeout_label(int32 seconds)
{
	static BStringFormat format(B_TRANSLATE("{0, plural, "
		"=1{# second}"
		"other{# seconds}}"));
	BString label;
	format.Format(label, seconds);
	return label;
}


static BString
width_label(int32 steps)
{
	BString label;
	label.SetToFormat(B_TRANSLATE("%d pixels"), (int)(steps * kWidthStep));
	return label;
}


void
PrefletWin::_BuildMobile()
{
	fMobile = new ListNavigator("mobile", false);
	ListPage* root = new ListPage("root", B_TRANSLATE_SYSTEM_NAME("Notifications"));
	BMobileKit::MetalButton* edit = new BMobileKit::MetalButton("edit",
		B_TRANSLATE("Edit"), new BMessage(kMobileEdit));
	root->AddBarView(edit);
	fMobile->SetRoot(root);
	fMobile->Hide();
}


void
PrefletWin::_SetMobileView(bool mobile)
{
	if (!fPresentation.Set(this, fMobile, mobile))
		return;
	if (mobile) {
		fMobile->PopToRoot();
		_RefreshMobile();
	}
}


void
PrefletWin::_RefreshMobile()
{
	if (!fPresentation.IsMobile())
		return;
	fMobile->ForEachPage([this](ListPage* page) { _BuildPage(page); });
}


void
PrefletWin::_BuildPage(ListPage* page)
{
	GeneralView* general = dynamic_cast<GeneralView*>(fMainView->PageAt(0));
	NotificationsView* apps
		= dynamic_cast<NotificationsView*>(fMainView->PageAt(1));
	if (general == NULL || apps == NULL)
		return;

	TableView* table = page->Table();
	table->RemoveRows();

	if (page->Is("duration")) {
		AddHeader(table, B_TRANSLATE("Show each notification for"));
		for (int32 seconds : kTimeouts) {
			BMessage* message = new BMessage(kMobileTimeout);
			message->AddInt32("value", seconds);
			AddChoice(table, timeout_label(seconds),
				general->Timeout() == seconds, message);
		}
		return;
	}
	if (page->Is("width")) {
		AddHeader(table, B_TRANSLATE("Window width"));
		int32 minimum, maximum;
		general->GetWidthLimits(&minimum, &maximum);
		for (int32 value = minimum; value <= maximum; value++) {
			BMessage* message = new BMessage(kMobileWidth);
			message->AddInt32("value", value);
			AddChoice(table, width_label(value), general->Width() == value,
				message, value == minimum ? B_TRANSLATE("Narrow")
					: value == maximum ? B_TRANSLATE("Wide") : NULL);
		}
		return;
	}
	if (page->Is("position")) {
		AddHeader(table, B_TRANSLATE("Position"));
		BMenu* menu = general->PositionMenu();
		for (int32 i = 0; i < menu->CountItems(); i++) {
			BMessage* message = new BMessage(kMobilePosition);
			message->AddInt32("value", i);
			AddChoice(table, menu->ItemAt(i)->Label(),
				menu->ItemAt(i)->IsMarked(), message);
		}
		return;
	}

	if (!page->Is("root")) {
		auto it = apps->Applications().find(page->Id());
		if (it == apps->Applications().end())
			return;
		AppUsage* app = it->second;
		auto toggle = [app, table](const char* title, bool value, uint32 what) {
			BMessage* message = new BMessage(what);
			message->AddString("signature", app->Signature());
			message->AddBool("value", !value);
			AddSwitch(table, title, NULL, value, message);
		};
		toggle(B_TRANSLATE("Allow notifications"), app->Allowed(), kMobileAllow);
		if (app->Allowed()) {
			AddHeader(table, B_TRANSLATE("Alerts"));
			toggle(B_TRANSLATE("Show banners"), app->ShowBanner(), kMobileBanner);
			toggle(B_TRANSLATE("Play sounds"), app->PlaySound(), kMobileSound);
			if (app->ShowBanner()) {
				AddHeader(table, B_TRANSLATE("Banners"));
				toggle(B_TRANSLATE("Show banner previews"), app->ShowPreview(),
					kMobilePreview);
				toggle(B_TRANSLATE("Keep banners visible"), app->Persistent(),
					kMobilePersistent);
			}
		}
		return;
	}

	// The root page
	bool enabled = general->NotificationsEnabled();
	AddSwitch(table, B_TRANSLATE("Enable notifications"), NULL, enabled,
		new BMessage(kMobileEnable));
	if (enabled) {
		AddSwitch(table, general->QuietLabel(),
			B_TRANSLATE("Keep notifications without banners or sounds"),
			general->Quiet(), new BMessage(kMobileQuiet));
		if (!general->Quiet()) {
			AddLinkRow(table, B_TRANSLATE("Pause for one hour"), NULL,
				new BMessage(kMobilePause), B_ROW_NO_ACCESSORY);
		}
		AddHeader(table, B_TRANSLATE("Style"));
		BMessage* message = new BMessage(kMobileOpen);
		message->AddString("page", "duration");
		message->AddString("title", B_TRANSLATE("Duration"));
		AddLinkRow(table, B_TRANSLATE("Duration"),
			timeout_label(general->Timeout()), message);
		message = new BMessage(kMobileOpen);
		message->AddString("page", "width");
		message->AddString("title", B_TRANSLATE("Width"));
		AddLinkRow(table, B_TRANSLATE("Window width"),
			width_label(general->Width()), message);
		BMenuItem* position = general->PositionMenu()->FindMarked();
		message = new BMessage(kMobileOpen);
		message->AddString("page", "position");
		message->AddString("title", B_TRANSLATE("Position"));
		AddLinkRow(table, B_TRANSLATE("Position"),
			position != NULL ? position->Label() : "", message);
	}

	// The applications by name, with delivery options on each page.
	AddHeader(table, B_TRANSLATE("Applications"));
	std::vector<AppUsage*> usages;
	for (const auto& entry : apps->Applications())
		usages.push_back(entry.second);
	std::sort(usages.begin(), usages.end(), [](AppUsage* a, AppUsage* b) {
		return strcasecmp(a->AppName(), b->AppName()) < 0;
	});
	for (AppUsage* usage : usages) {
		BMessage* message = new BMessage(kMobileOpen);
		message->AddString("page", usage->Signature());
		message->AddString("title", usage->AppName());
		const char* detail = B_TRANSLATE("Muted");
		if (usage->Allowed()) {
			if (usage->ShowBanner())
				detail = usage->PlaySound() ? B_TRANSLATE("Banners and sounds")
					: B_TRANSLATE("Banners");
			else
				detail = usage->PlaySound() ? B_TRANSLATE("Sounds")
					: B_TRANSLATE("Deliver quietly");
		}
		TableRow* row = AddLinkRow(table, usage->AppName(), detail, message);
		BMessage* remove = new BMessage(kMobileRemove);
		remove->AddString("signature", usage->Signature());
		row->SetDeleteMessage(remove);
	}
	AddLinkRow(table, B_TRANSLATE("Add application" B_UTF8_ELLIPSIS), NULL,
		new BMessage(kMobileAdd), B_ROW_NO_ACCESSORY)->SetGlyph(
			BMobileKit::B_GLYPH_ADD);

	if (_RevertPossible() || _DefaultsPossible()) {
		AddHeader(table, B_TRANSLATE("Reset"));
		if (_RevertPossible()) {
			AddLinkRow(table, B_TRANSLATE("Revert"),
				B_TRANSLATE("Back to the settings from when this opened"),
				new BMessage(kRevert), B_ROW_NO_ACCESSORY);
		}
		if (_DefaultsPossible()) {
			AddLinkRow(table, B_TRANSLATE("Defaults"), NULL,
				new BMessage(kDefaults), B_ROW_NO_ACCESSORY);
		}
	}
}


bool
PrefletWin::_MobileMessage(BMessage* message)
{
	if (message->what == BMobileKit::B_MOBILE_VIEW_CHANGED) {
		_SetMobileView(message->GetBool("mobile", false));
		return true;
	}

	GeneralView* general = dynamic_cast<GeneralView*>(fMainView->PageAt(0));
	NotificationsView* apps
		= dynamic_cast<NotificationsView*>(fMainView->PageAt(1));
	if (general == NULL || apps == NULL)
		return false;

	switch (message->what) {
		case kMobileEnable:
			general->SetNotificationsEnabled(!general->NotificationsEnabled());
			return true;

		case kMobileOpen:
		{
			ListPage* page = new ListPage(message->GetString("page", ""),
				message->GetString("title", ""));
			fMobile->Push(page);
			_BuildPage(page);
			return true;
		}

		case kMobileTimeout:
		case kMobileWidth:
		case kMobilePosition:
		{
			int32 value = message->GetInt32("value", 0);
			if (message->what == kMobileTimeout)
				general->SetTimeout(value);
			else if (message->what == kMobileWidth)
				general->SetWidth(value);
			else
				general->SetPosition(value);
			// the choice made, back to the list
			fMobile->Back(fMobile->TopPage());
			return true;
		}

		case kMobilePause:
			general->PauseOneHour();
			return true;

		case kMobileQuiet:
			general->SetQuiet(!general->Quiet());
			return true;

		case kMobileAllow:
		case kMobileBanner:
		case kMobileSound:
		case kMobilePreview:
		case kMobilePersistent:
		{
			auto it = apps->Applications().find(message->GetString("signature", ""));
			if (it == apps->Applications().end())
				return true;
			AppUsage* app = it->second;
			bool value = message->GetBool("value", true);
			switch (message->what) {
				case kMobileAllow:
					app->SetAllowed(value);
					break;
				case kMobileBanner:
					app->SetBanner(value);
					break;
				case kMobileSound:
					app->SetSound(value);
					break;
				case kMobilePreview:
					app->SetPreview(value);
					break;
				case kMobilePersistent:
					app->SetPersistent(value);
					break;
			}
			apps->DeliveryChanged(app);
			return true;
		}

		case kMobileRemove:
			apps->RemoveApplication(message->GetString("signature", ""));
			return true;

		case kMobileAdd:
			apps->AddApplication();
			return true;

		case kMobileEdit:
		{
			TableView* table = fMobile->Root()->Table();
			table->SetEditing(!table->IsEditing());
			BView* edit = fMobile->Root()->FindView("edit");
			if (BMobileKit::MetalButton* button
					= dynamic_cast<BMobileKit::MetalButton*>(edit)) {
				button->SetLabel(table->IsEditing()
					? B_TRANSLATE("Done") : B_TRANSLATE("Edit"));
			}
			return true;
		}
	}
	return false;
}
