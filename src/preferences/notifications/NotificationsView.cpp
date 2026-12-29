/*
 * Copyright 2010-2017, Haiku, Inc. All Rights Reserved.
 * Copyright 2009, Pier Luigi Fiorini.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Pier Luigi Fiorini, pierluigi.fiorini@gmail.com
 *		Brian Hill, supernova@tycho.email
 */

#include <Alert.h>
#include <Button.h>
#include <Catalog.h>
#include <CheckBox.h>
#include <ColumnListView.h>
#include <ColumnTypes.h>
#include <Directory.h>
#include <FindDirectory.h>
#include <LayoutBuilder.h>
#include <Notification.h>
#include <Path.h>
#include <TextControl.h>
#include <Window.h>

#include <notification/Notifications.h>
#include <notification/NotificationReceived.h>

#include "NotificationsConstants.h"
#include "NotificationsView.h"

#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "NotificationView"

// Applications column indexes
const int32 kAppNameIndex = 0;
const int32 kAppEnabledIndex = 1;


AppRow::AppRow(const char* name, const char* signature, bool allowed)
	:
	BRow(),
	fName(name),
	fSignature(signature),
	fAllowed(allowed)
{
	SetField(new BStringField(fName.String()), kAppNameIndex);
	BString text = fAllowed ? B_TRANSLATE("Allowed") : B_TRANSLATE("Muted");
	SetField(new BStringField(text.String()), kAppEnabledIndex);
}


void
AppRow::SetAllowed(bool allowed)
{
	fAllowed = allowed;
	RefreshEnabledField();
}


void
AppRow::RefreshEnabledField()
{
	BStringField* field = (BStringField*)GetField(kAppEnabledIndex);
	BString text = fAllowed ? B_TRANSLATE("Allowed") : B_TRANSLATE("Muted");
	field->SetString(text.String());
	Invalidate();
}


NotificationsView::NotificationsView(SettingsHost* host)
	:
	SettingsPane("apps", host),
	fSelectedRow(NULL)
{
	// Applications list
	fApplications = new BColumnListView(B_TRANSLATE("Applications"),
		0, B_FANCY_BORDER, false);
	fApplications->SetSelectionMode(B_SINGLE_SELECTION_LIST);
	fApplications->SetSelectionMessage(new BMessage(kApplicationSelected));

	float colWidth = be_plain_font->StringWidth(B_TRANSLATE("Application"))
		+ (kCLVTitlePadding * 2);
	fAppCol = new BStringColumn(B_TRANSLATE("Application"), colWidth * 2,
		colWidth, colWidth * 4, B_TRUNCATE_END, B_ALIGN_LEFT);
	fApplications->AddColumn(fAppCol, kAppNameIndex);

	colWidth = be_plain_font->StringWidth(B_TRANSLATE("Status"))
		+ (kCLVTitlePadding * 2);
	fAppEnabledCol = new BStringColumn(B_TRANSLATE("Status"), colWidth * 1.5,
		colWidth, colWidth * 3, B_TRUNCATE_END, B_ALIGN_LEFT);
	fApplications->AddColumn(fAppEnabledCol, kAppEnabledIndex);
	fApplications->SetSortColumn(fAppCol, true, true);
	
	fAddButton = new BButton("add_app", B_TRANSLATE("Add" B_UTF8_ELLIPSIS),
		new BMessage(kAddApplication));
	fRemoveButton = new BButton("add_app", B_TRANSLATE("Remove"),
		new BMessage(kRemoveApplication));
	fRemoveButton->SetEnabled(false);
	
	fMuteAll = new BCheckBox("block", B_TRANSLATE("Mute notifications from "
		"this application"),
		new BMessage(kMuteChanged));

	fBanner = new BCheckBox("banner", B_TRANSLATE("Show banners"),
		new BMessage(kMuteChanged));
	fSound = new BCheckBox("sound", B_TRANSLATE("Play sounds"),
		new BMessage(kMuteChanged));

	fPreview = new BCheckBox("preview", B_TRANSLATE("Show banner previews"),
		new BMessage(kMuteChanged));
	fPreview->SetToolTip(B_TRANSLATE("When off, banners show only the app name "
		"and a generic message. Open Notification Center to read the details."));
	fPersistent = new BCheckBox("persistent", B_TRANSLATE("Keep banners visible"),
		new BMessage(kMuteChanged));

	// Add views
	BLayoutBuilder::Group<>(this, B_VERTICAL)
		.AddGroup(B_HORIZONTAL)
			.Add(fApplications)
			.AddGroup(B_VERTICAL)
				.Add(fAddButton)
				.Add(fRemoveButton)
				.AddGlue()
			.End()
		.End()
		.Add(fMuteAll)
		.AddGroup(B_HORIZONTAL)
			.Add(fBanner)
			.Add(fSound)
			.AddGlue()
		.End()
		.AddGroup(B_HORIZONTAL)
			.Add(fPreview)
			.Add(fPersistent)
			.AddGlue()
		.End()
		.SetInsets(B_USE_WINDOW_SPACING, B_USE_WINDOW_SPACING,
			B_USE_WINDOW_SPACING, B_USE_DEFAULT_SPACING);

	// Set button sizes
	float maxButtonWidth = std::max(fAddButton->PreferredSize().Width(),
		fRemoveButton->PreferredSize().Width());
	fAddButton->SetExplicitMaxSize(BSize(maxButtonWidth, B_SIZE_UNSET));
	fRemoveButton->SetExplicitMaxSize(BSize(maxButtonWidth, B_SIZE_UNSET));

	// File Panel
	fPanelFilter = new AppRefFilter();
	fAddAppPanel = new BFilePanel(B_OPEN_PANEL, NULL, NULL, B_FILE_NODE, false,
		NULL, fPanelFilter);
}


NotificationsView::~NotificationsView()
{
	for (const auto& filter : fAppFilters)
		delete filter.second;
	delete fAddAppPanel;
	delete fPanelFilter;
}


void
NotificationsView::AttachedToWindow()
{
	fApplications->SetTarget(this);
	fApplications->SetInvocationMessage(new BMessage(kApplicationSelected));
	fAddButton->SetTarget(this);
	fRemoveButton->SetTarget(this);
	fMuteAll->SetTarget(this);
	fBanner->SetTarget(this);
	fSound->SetTarget(this);
	fPreview->SetTarget(this);
	fPersistent->SetTarget(this);
	fAddAppPanel->SetTarget(this);
	_RecallItemSettings();
}


void
NotificationsView::MessageReceived(BMessage* msg)
{
	switch (msg->what) {
		case kApplicationSelected:
		{
			Window()->Lock();
			_ClearItemSettings();
			_UpdateSelectedItem();
			_RecallItemSettings();
			Window()->Unlock();
			break;
		}
		case kMuteChanged:
		{
			if (fSelectedRow == NULL)
				break;
			auto it = fAppFilters.find(fSelectedRow->Signature());
			if (it == fAppFilters.end())
				break;
			AppUsage* app = it->second;
			app->SetAllowed(!fMuteAll->Value());
			app->SetBanner(fBanner->Value());
			app->SetSound(fSound->Value());
			app->SetPreview(fPreview->Value());
			app->SetPersistent(fPersistent->Value());
			DeliveryChanged(app);
			break;
		}
		case kAddApplication:
		{
			BMessage addmsg(kAddApplicationRef);
			fAddAppPanel->SetMessage(&addmsg);
			fAddAppPanel->Show();
			break;
		}
		case kAddApplicationRef:
		{
			entry_ref srcRef;
			msg->FindRef("refs", &srcRef);
			BEntry srcEntry(&srcRef, true);
			BPath path(&srcEntry);
			BNode node(&srcEntry);
			char *buf = new char[B_ATTR_NAME_LENGTH];
			ssize_t size;
			if ( (size = node.ReadAttr("BEOS:APP_SIG", 0, 0, buf,
				B_ATTR_NAME_LENGTH)) > 0 )
			{
				// Search for already existing app
				appusage_t::iterator it = fAppFilters.find(buf);
				if (it != fAppFilters.end()) {
					BString text(path.Leaf());
					text.Append(B_TRANSLATE_COMMENT(" is already listed",
							"Alert message"));
					BAlert* alert = new BAlert("", text.String(),
						B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL,
						B_WARNING_ALERT);
					alert->Go(NULL);
				} else {
					AppUsage* appUsage = new AppUsage(path.Leaf(), buf, true);
					fAppFilters[appUsage->Signature()] = appUsage;
					AppRow* row = new AppRow(appUsage->AppName(),
						appUsage->Signature(), appUsage->Allowed());
					fApplications->AddRow(row);
					fApplications->DeselectAll();
					fApplications->AddToSelection(row);
					fApplications->ScrollTo(row);
					_UpdateSelectedItem();
					_RecallItemSettings();
					//row->Invalidate();
					//fApplications->InvalidateRow(row);
					// TODO redraw row properly
					Window()->PostMessage(kApply);
				}
			} else {
				BAlert* alert = new BAlert("",
					B_TRANSLATE_COMMENT("Application does not have "
						"a valid signature", "Alert message"),
					B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL,
					B_WARNING_ALERT);
				alert->Go(NULL);
			}
			delete[] buf;
			break;
		}
		case kRemoveApplication:
		{
			if (fSelectedRow) {
				appusage_t::iterator it = fAppFilters.find(fSelectedRow->Signature());
				if (it != fAppFilters.end()) {
					BMessage forget(kForgetNotificationApp);
					forget.AddString("signature", it->first);
					BMessenger(kNotificationServerSignature).SendMessage(&forget);
					fDiscovered.erase(it->first);
					delete it->second;
					fAppFilters.erase(it);
				}
				fApplications->RemoveRow(fSelectedRow);
				delete fSelectedRow;
				fSelectedRow = NULL;
				_ClearItemSettings();
				_UpdateSelectedItem();
				_RecallItemSettings();
				Window()->PostMessage(kApply);
			}
			break;
		}
		default:
			BView::MessageReceived(msg);
			break;
	}
}


void
NotificationsView::DeliveryChanged(AppUsage* app)
{
	fDiscovered.erase(app->Signature());
	for (int32 i = 0; i < fApplications->CountRows(); i++) {
		AppRow* row = dynamic_cast<AppRow*>(fApplications->RowAt(i));
		if (row != NULL && strcmp(row->Signature(), app->Signature()) == 0)
			row->SetAllowed(app->Allowed());
	}
	_RecallItemSettings();
	Window()->PostMessage(kApply);
}


void
NotificationsView::RemoveApplication(const char* signature)
{
	for (int32 i = 0; i < fApplications->CountRows(); i++) {
		AppRow* row = dynamic_cast<AppRow*>(fApplications->RowAt(i));
		if (row != NULL && strcmp(row->Signature(), signature) == 0) {
			fApplications->DeselectAll();
			fApplications->AddToSelection(row);
			_UpdateSelectedItem();
			BMessage message(kRemoveApplication);
			MessageReceived(&message);
			return;
		}
	}
}


void
NotificationsView::AddApplication()
{
	BMessage message(kAddApplication);
	MessageReceived(&message);
}


status_t
NotificationsView::Load(BMessage& settings)
{
	type_code type;
	int32 count = 0;

	settings.GetInfo("app_usage", &type, &count);

	// Clean filters
	appusage_t::iterator auIt;
	for (auIt = fAppFilters.begin(); auIt != fAppFilters.end(); auIt++)
		delete auIt->second;
	fAppFilters.clear();
	fDiscovered.clear();
	fSelectedRow = NULL;

	// Add new filters
	for (int32 i = 0; i < count; i++) {
		AppUsage* app = new AppUsage();
		if (settings.FindFlat("app_usage", i, app) != B_OK
			|| !fAppFilters.emplace(app->Signature(), app).second)
			delete app;
	}

	// Discovery is optional. Loading preferences must also work offline.
	BMessenger server(kNotificationServerSignature);
	BMessage query(kRecentNotificationApps), recent;
	if (server.IsValid() && server.SendMessage(&query, &recent, 100000, 250000) == B_OK) {
		const char* signature;
		const char* name;
		for (int32 i = 0; recent.FindString("signature", i, &signature) == B_OK
				&& recent.FindString("name", i, &name) == B_OK; i++) {
			if (fAppFilters.find(signature) == fAppFilters.end()) {
				fAppFilters[signature] = new AppUsage(name, signature);
				fDiscovered.insert(signature);
			}
		}
	}

	// Load the applications list
	_PopulateApplications();

	return B_OK;
}


status_t
NotificationsView::Save(BMessage& storage)
{
	for (const auto& filter : fAppFilters) {
		if (fDiscovered.count(filter.first) == 0)
			storage.AddFlat("app_usage", filter.second);
	}

	return B_OK;
}


void
NotificationsView::_ClearItemSettings()
{
	fMuteAll->SetValue(B_CONTROL_OFF);
}


void
NotificationsView::_UpdateSelectedItem()
{
	fSelectedRow = dynamic_cast<AppRow*>(fApplications->CurrentSelection());
	
}


void
NotificationsView::_RecallItemSettings()
{
	AppUsage* app = NULL;
	if (fSelectedRow != NULL) {
		auto it = fAppFilters.find(fSelectedRow->Signature());
		if (it != fAppFilters.end())
			app = it->second;
	}
	fRemoveButton->SetEnabled(app != NULL);
	fMuteAll->SetEnabled(app != NULL);
	fMuteAll->SetValue(app != NULL && !app->Allowed());
	fBanner->SetEnabled(app != NULL && app->Allowed());
	fSound->SetEnabled(app != NULL && app->Allowed());
	fBanner->SetValue(app != NULL && app->ShowBanner());
	fSound->SetValue(app != NULL && app->PlaySound());
	bool banner = app != NULL && app->Allowed() && app->ShowBanner();
	fPreview->SetEnabled(banner);
	fPersistent->SetEnabled(banner);
	fPreview->SetValue(app != NULL && app->ShowPreview());
	fPersistent->SetValue(app != NULL && app->Persistent());
}


status_t
NotificationsView::Revert()
{
	return B_OK;
}


bool
NotificationsView::RevertPossible()
{
	return false;
}


status_t
NotificationsView::Defaults()
{
	return B_OK;
}


bool
NotificationsView::DefaultsPossible()
{
	return false;
}


bool
NotificationsView::UseDefaultRevertButtons()
{
	return false;
}


void
NotificationsView::_PopulateApplications()
{
	fApplications->Clear();

	appusage_t::iterator it;
	for (it = fAppFilters.begin(); it != fAppFilters.end(); ++it) {
		AppUsage* appUsage = it->second;
		AppRow* row = new AppRow(appUsage->AppName(),
			appUsage->Signature(), appUsage->Allowed());
		fApplications->AddRow(row);
	}
}
