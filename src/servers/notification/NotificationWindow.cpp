/*
 * Copyright 2010-2017, Haiku, Inc. All Rights Reserved.
 * Copyright 2008-2009, Pier Luigi Fiorini. All Rights Reserved.
 * Copyright 2004-2008, Michael Davidson. All Rights Reserved.
 * Copyright 2004-2007, Mikael Eiman. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Michael Davidson, slaad@bong.com.au
 *		Mikael Eiman, mikael@eiman.tv
 *		Pier Luigi Fiorini, pierluigi.fiorini@gmail.com
 *		Brian Hill, supernova@tycho.email
 */
#include "NotificationWindow.h"

#include <algorithm>

#include <Alert.h>
#include <Application.h>
#include <Beep.h>
#include <Catalog.h>
#include <Deskbar.h>
#include <Directory.h>
#include <File.h>
#include <FindDirectory.h>
#include <GroupLayout.h>
#include <MessageRunner.h>
#include <NodeMonitor.h>
#include <Notifications.h>
#include <Path.h>
#include <Point.h>
#include <PropertyInfo.h>
#include <Screen.h>

#include "AppGroupView.h"
#include "AppUsage.h"
#include "NotificationCenterWindow.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "NotificationWindow"


static const uint32 kRefreshCenter = 'ncRf';


property_info main_prop_list[] = {
	{"message", {B_GET_PROPERTY, 0}, {B_INDEX_SPECIFIER, 0},
		"get a message"},
	{"message", {B_COUNT_PROPERTIES, 0}, {B_DIRECT_SPECIFIER, 0},
		"count messages"},
	{"message", {B_CREATE_PROPERTY, 0}, {B_DIRECT_SPECIFIER, 0},
		"create a message"},
	{"message", {B_SET_PROPERTY, 0}, {B_INDEX_SPECIFIER, 0},
		"modify a message"},

	{ 0 }
};


/**
 * Checks if notification position overlaps with
 * deskbar position
 */
static bool
is_overlapping(deskbar_location deskbar,
		uint32 notification) {
	if (deskbar == B_DESKBAR_RIGHT_TOP
			&& notification == (B_FOLLOW_RIGHT | B_FOLLOW_TOP))
		return true;
	if (deskbar == B_DESKBAR_RIGHT_BOTTOM
			&& notification == (B_FOLLOW_RIGHT | B_FOLLOW_BOTTOM))
		return true;
	if (deskbar == B_DESKBAR_LEFT_TOP
			&& notification == (B_FOLLOW_LEFT | B_FOLLOW_TOP))
		return true;
	if (deskbar == B_DESKBAR_LEFT_BOTTOM
			&& notification == (B_FOLLOW_LEFT | B_FOLLOW_BOTTOM))
		return true;
	if (deskbar == B_DESKBAR_TOP
			&& (notification == (B_FOLLOW_LEFT | B_FOLLOW_TOP)
			|| notification == (B_FOLLOW_RIGHT | B_FOLLOW_TOP)))
		return true;
	if (deskbar == B_DESKBAR_BOTTOM
			&& (notification == (B_FOLLOW_LEFT | B_FOLLOW_BOTTOM)
			|| notification == (B_FOLLOW_RIGHT | B_FOLLOW_BOTTOM)))
		return true;
	return false;
}


NotificationWindow::NotificationWindow()
	:
	BWindow(BRect(0, 0, -1, -1), B_TRANSLATE_MARK("Notification"),
		B_BORDERED_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL, B_AVOID_FRONT
		| B_AVOID_FOCUS | B_NOT_CLOSABLE | B_NOT_ZOOMABLE | B_NOT_MINIMIZABLE
		| B_NOT_RESIZABLE | B_NOT_MOVABLE | B_AUTO_UPDATE_SIZE_LIMITS,
		B_ALL_WORKSPACES),
	fCenter(NULL),
	fRefreshPending(false),
	fWidth(0),
	fShouldRun(true)
{
	status_t result = find_directory(B_USER_CACHE_DIRECTORY, &fCachePath);
	fCachePath.Append("Notifications");
	BDirectory cacheDir;
	result = cacheDir.SetTo(fCachePath.Path());
	if (result == B_ENTRY_NOT_FOUND)
		cacheDir.CreateDirectory(fCachePath.Path(), NULL);

	SetLayout(new BGroupLayout(B_VERTICAL, 0));

	_LoadSettings(true);

	// Start the message loop
	Hide();
	Show();
}


NotificationWindow::~NotificationWindow()
{
	fHistory.Clear(false);
	appfilter_t::iterator aIt;
	for (aIt = fAppFilters.begin(); aIt != fAppFilters.end(); aIt++)
		delete aIt->second;
}


bool
NotificationWindow::QuitRequested()
{
	appview_t::iterator aIt;
	for (aIt = fAppViews.begin(); aIt != fAppViews.end(); aIt++) {
		aIt->second->RemoveSelf();
		delete aIt->second;
	}

	BMessenger(be_app).SendMessage(B_QUIT_REQUESTED);
	return BWindow::QuitRequested();
}


void
NotificationWindow::WorkspaceActivated(int32 /*workspace*/, bool active)
{
	// Ensure window is in the correct position
	if (active)
		SetPosition();
}


void
NotificationWindow::FrameResized(float width, float height)
{
	SetPosition();
}


void
NotificationWindow::ScreenChanged(BRect frame, color_space mode)
{
	SetPosition();
}


void
NotificationWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case B_NODE_MONITOR:
		{
			_LoadSettings();
			break;
		}
		case kQuietDeadline:
			if (fQuiet.CheckDeadline(this))
				_UpdateCenter();
			break;

		case kRecentNotificationApps:
		{
			BMessage reply(B_REPLY);
			for (const auto& app : fRecentApps) {
				reply.AddString("signature", app.first);
				reply.AddString("name", app.second);
			}
			message->SendReply(&reply);
			break;
		}

		case kForgetNotificationApp:
			_ForgetApp(message->GetString("signature", ""));
			break;

		case kRefreshCenter:
			fRefreshPending = false;
			_UpdateCenter();
			break;

		case kShowNotificationCenter:
			_UpdateCenter(true);
			break;

		case kNotificationMessage:
		{
			if (!fShouldRun)
				break;

			BMessage reply(B_REPLY);
			BNotification* notification = new BNotification(message);
			if (notification->InitCheck() != B_OK) {
				delete notification;
				reply.what = B_MESSAGE_NOT_UNDERSTOOD;
				reply.AddInt32("error", B_ERROR);
			} else {
				auto it = fAppFilters.find(BString(notification->SourceSignature()));
				AppUsage* policy = it != fAppFilters.end() ? it->second : NULL;
				if (policy != NULL && !policy->Allowed()) {
					delete notification;
					reply.AddInt32("error", B_NOT_ALLOWED);
				} else {
					_Deliver(*message, notification, policy);
					reply.AddInt32("error", B_OK);
				}
			}
			message->SendReply(&reply);
			break;
		}

		case kExpireBanner:
		case kFinishNotice:
		{
			if (message->IsSourceRemote())
				break;
			int64 serial;
			for (int32 i = 0; message->FindInt64("serial", i, &serial) == B_OK; i++) {
				const NotificationEntry* entry = fHistory.Find(serial);
				if (entry == NULL)
					continue;
				int32 button = message->GetInt32("button", -1);
				if (button > 0 && !entry->archive.HasString("_buttons", button - 1))
					continue;

				_RemoveBanner(serial);
				if (message->what == kExpireBanner)
					fHistory.Expire(serial);
				else
					fHistory.Remove(serial, button, true, message->GetBool("center", false));
			}
			_ShowHide();
			if (message->what == kExpireBanner)
				_QueueRefresh();
			else
				_UpdateCenter();
			break;
		}
		default:
			BWindow::MessageReceived(message);
	}
}


void
NotificationWindow::_ForgetApp(const BString& signature)
{
	for (auto it = fRecentApps.begin(); it != fRecentApps.end(); ++it) {
		if (it->first == signature) {
			fRecentApps.erase(it);
			return;
		}
	}
}


void
NotificationWindow::_Deliver(BMessage& request, BNotification* notification,
	const AppUsage* policy)
{
	BString signature(notification->SourceSignature());
	BString name(notification->SourceName());
	if (!signature.IsEmpty() && !name.IsEmpty()
		&& signature.Length() < B_MIME_TYPE_LENGTH && name.Length() < B_FILE_NAME_LENGTH) {
		_ForgetApp(signature);
		fRecentApps.emplace_front(signature, name);
		if (fRecentApps.size() > 50)
			fRecentApps.pop_back();
	}

	bool quiet = fQuiet.Active();
	bool banner = !quiet && (policy == NULL || policy->ShowBanner());
	bool sound = !quiet && (policy == NULL || policy->PlaySound());
	const int32 type = notification->Type();
	if (sound && type >= B_INFORMATION_NOTIFICATION && type < B_PROGRESS_NOTIFICATION)
		system_beep(kSoundNames[type]);

	bool preview = policy == NULL || policy->ShowPreview();
	const char* summary = B_TRANSLATE("New notification");
	bigtime_t timeout = policy != NULL && policy->Persistent()
		? B_INFINITE_TIMEOUT : request.GetInt64("timeout", fTimeout);
	BMessenger shell("application/x-vnd.airOS-MobileShell");
	if (shell.IsValid()) {
		BMessage notice(request), accepted;
		notice.what = kMobileNotification;
		notice.RemoveName("_icon");
		notice.SetInt64("timeout", timeout);
		notice.SetBool("show_banner", banner);
		notice.RemoveName("banner_summary");
		if (!preview)
			notice.AddString("banner_summary", summary);
		if (shell.SendMessage(&notice, &accepted, 100000, 500000) == B_OK
			&& accepted.what == kMobileNotification) {
			delete notification;
			return;
		}
	}

	int64 retired;
	int32 previous;
	const NotificationEntry& entry = fHistory.Add(request, &retired, &previous);
	if (sound && type == B_PROGRESS_NOTIFICATION
		&& previous != (int)(notification->Progress() * 100))
		system_beep(kSoundNames[type]);

	if (banner) {
		// Keep the original archive for deliberate access from the center.
		// Supply only display-safe fields to the banner and group header.
		BMessage summaryRequest;
		if (!preview) {
			summaryRequest.AddInt32("_type", B_INFORMATION_NOTIFICATION);
			summaryRequest.AddString("_group", name);
			summaryRequest.AddString("_title", summary);
			delete notification;
			notification = new BNotification(&summaryRequest);
		}
		group_key key(signature, notification->Group());
		AppGroupView*& group = fAppViews[key];
		if (group == NULL) {
			group = new AppGroupView(key.second.IsEmpty() ? NULL : key.second.String());
			GetLayout()->AddView(group);
		}
		group->AddInfo(new NotificationView(notification, timeout, entry.serial,
			preview ? request : summaryRequest));
	} else
		delete notification;

	// Insert first to preserve the group's position and collapsed state.
	if (retired >= 0)
		_RemoveBanner(retired);
	if (banner)
		SetPosition();
	_ShowHide();
	_QueueRefresh();
}


void
NotificationWindow::_RemoveBanner(int64 serial)
{
	for (auto it = fAppViews.begin(); it != fAppViews.end(); ++it) {
		AppGroupView* group = it->second;
		if (!group->RemoveInfo(serial))
			continue;
		if (!group->HasChildren()) {
			fAppViews.erase(it);
			group->RemoveSelf();
			delete group;
		}
		return;
	}
}


// Coalesce bursts of progress updates before rebuilding a visible list.
void
NotificationWindow::_QueueRefresh()
{
	if (fCenter == NULL || fRefreshPending)
		return;
	BMessage request(kRefreshCenter);
	fRefreshPending = BMessageRunner::StartSending(this, &request, 100000, 1) == B_OK;
}


void
NotificationWindow::_UpdateCenter(bool show)
{
	if (fCenter == NULL) {
		if (!show)
			return;
		fCenter = new NotificationCenterWindow(BMessenger(this));
		fCenter->Run();
	}
	if (fCenter->LockWithTimeout(show ? 100000 : 0) != B_OK) {
		if (show)
			PostMessage(kShowNotificationCenter);
		else
			_QueueRefresh();
		return;
	}

	if (show || !fCenter->IsHidden())
		fCenter->Refresh(fHistory.Items(), fQuiet.Active());
	if (show) {
		fCenter->SetWorkspaces(B_CURRENT_WORKSPACE);
		if (fCenter->IsHidden())
			fCenter->Show();
		else
			fCenter->Activate();
	}
	fCenter->Unlock();
}


int32
NotificationWindow::Timeout()
{
	return fTimeout;
}


float
NotificationWindow::Width()
{
	return fWidth;
}


void
NotificationWindow::_ShowHide()
{
	if (fAppViews.empty()) {
		if (!IsHidden())
			Hide();
		return;
	}

	if (IsHidden())
		Show();
}


void
NotificationWindow::SetPosition()
{
	Layout(true);

	BRect bounds = DecoratorFrame();
	float width = Bounds().Width() + 1;
	float height = Bounds().Height() + 1;

	float leftOffset = Frame().left - bounds.left;
	float topOffset = Frame().top - bounds.top + 1;
	float rightOffset = bounds.right - Frame().right;
	float bottomOffset = bounds.bottom - Frame().bottom;
		// Size of the borders around the window

	float x = Frame().left;
	float y = Frame().top;
		// If we cant guess, don't move...
	BPoint location(x, y);

	BDeskbar deskbar;

	// If notification and deskbar position are same
	// then follow deskbar position
	bool overlapping = is_overlapping(deskbar.Location(), fPosition);
	uint32 position = overlapping ? B_FOLLOW_DESKBAR : fPosition;

	if (position == B_FOLLOW_DESKBAR) {
		BRect frame = deskbar.Frame();
		switch (deskbar.Location()) {
			case B_DESKBAR_TOP:
				// In case of overlapping here or for bottom
				// use user's notification position
				y = frame.bottom + topOffset;
				x = (fPosition == (B_FOLLOW_LEFT | B_FOLLOW_TOP))
					? frame.left + rightOffset
					: frame.right - width + rightOffset;
				break;
			case B_DESKBAR_BOTTOM:
				y = frame.top - height - bottomOffset;
				x = (fPosition == (B_FOLLOW_LEFT | B_FOLLOW_BOTTOM))
					? frame.left + rightOffset
					: frame.right - width + rightOffset;
				break;
			case B_DESKBAR_RIGHT_TOP:
				y = frame.top - topOffset + 1;
				x = frame.left - width - rightOffset;
				break;
			case B_DESKBAR_LEFT_TOP:
				y = frame.top - topOffset + 1;
				x = frame.right + leftOffset;
				break;
			case B_DESKBAR_RIGHT_BOTTOM:
				y = frame.bottom - height + bottomOffset;
				x = frame.left - width - rightOffset;
				break;
			case B_DESKBAR_LEFT_BOTTOM:
				y = frame.bottom - height + bottomOffset;
				x = frame.right + leftOffset;
				break;
			default:
				break;
		}
		location = BPoint(x, y);
	} else if (position == (B_FOLLOW_RIGHT | B_FOLLOW_BOTTOM)) {
		location = BScreen().Frame().RightBottom();
		location -= BPoint(width, height);
	} else if (position == (B_FOLLOW_LEFT | B_FOLLOW_BOTTOM)) {
		location = BScreen().Frame().LeftBottom();
		location -= BPoint(0, height);
	} else if (position == (B_FOLLOW_RIGHT | B_FOLLOW_TOP)) {
		location = BScreen().Frame().RightTop();
		location -= BPoint(width, 0);
	} else if (position == (B_FOLLOW_LEFT | B_FOLLOW_TOP)) {
		location = BScreen().Frame().LeftTop();
	}

	MoveTo(location);
}


void
NotificationWindow::_LoadSettings(bool startMonitor)
{
	BPath path;
	BMessage settings;

	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK)
		return;

	path.Append(kSettingsFile);

	BFile file(path.Path(), B_READ_ONLY | B_CREATE_FILE);
	if (settings.Unflatten(&file) != B_OK && !startMonitor)
		return;

	_LoadGeneralSettings(settings);
	_LoadDisplaySettings(settings);
	_LoadAppFilters(settings);
	_UpdateCenter();

	if (startMonitor) {
		node_ref nref;
		BEntry entry(path.Path());
		entry.GetNodeRef(&nref);

		if (watch_node(&nref, B_WATCH_ALL, BMessenger(this)) != B_OK) {
			BAlert* alert = new BAlert(B_TRANSLATE("Warning"),
				B_TRANSLATE("Couldn't start general settings monitor.\n"
					"Live filter changes disabled."), B_TRANSLATE("OK"));
			alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
			alert->Go(NULL);
		}
	}
}


void
NotificationWindow::_LoadAppFilters(BMessage& settings)
{
	for (auto& filter : fAppFilters)
		delete filter.second;
	fAppFilters.clear();

	type_code type;
	int32 count = 0;

	if (settings.GetInfo("app_usage", &type, &count) != B_OK)
		return;

	for (int32 i = 0; i < count; i++) {
		AppUsage* app = new AppUsage();
		if (settings.FindFlat("app_usage", i, app) != B_OK
			|| !fAppFilters.emplace(app->Signature(), app).second)
			delete app;
	}
}


void
NotificationWindow::_LoadGeneralSettings(BMessage& settings)
{
	fQuiet.Set(NotificationQuietMode::Read(settings), this);
	if (settings.FindBool(kAutoStartName, &fShouldRun) == B_OK) {
		if (fShouldRun == false) {
			// We should not start. Quit the app!
			be_app_messenger.SendMessage(B_QUIT_REQUESTED);
		}
	} else
		fShouldRun = true;

	if (settings.FindInt32(kTimeoutName, &fTimeout) != B_OK)
		fTimeout = kDefaultTimeout;
	fTimeout *= 1000000;
		// Convert from seconds to microseconds
}


void
NotificationWindow::_LoadDisplaySettings(BMessage& settings)
{
	float originalWidth = fWidth;
	if (settings.FindFloat(kWidthName, &fWidth) != B_OK)
		fWidth = kDefaultWidth * be_plain_font->Size() / 12.0f;
	if (originalWidth != fWidth)
		GetLayout()->SetExplicitSize(BSize(fWidth, B_SIZE_UNSET));

	int32 position;
	if (settings.FindInt32(kNotificationPositionName, &position) != B_OK)
		fPosition = kDefaultNotificationPosition;
	else
		fPosition = position;

	// Notify the views about the change
	appview_t::iterator aIt;
	for (aIt = fAppViews.begin(); aIt != fAppViews.end(); ++aIt) {
		AppGroupView* view = aIt->second;
		view->Invalidate();
	}
}
