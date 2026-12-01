/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "Utilities.h"

#include <time.h>

#include <Bitmap.h>
#include <Catalog.h>
#include <DateTimeFormat.h>
#include <Entry.h>
#include <FindDirectory.h>
#include <Path.h>
#include <Roster.h>
#include <StringFormat.h>
#include <StringForSize.h>
#include <TimeFormat.h>
#include <View.h>

#include <CloudStorage.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "CloudStorage"


BMessenger
CloudServer()
{
	BMessenger server(kCloudStorageServerSignature);
	if (server.IsValid())
		return server;
	be_roster->Launch(kCloudStorageServerSignature);
	for (int i = 0; i < 40 && !server.IsValid(); i++) {
		snooze(50000);
		server = BMessenger(kCloudStorageServerSignature);
	}
	return server;
}


status_t
CloudRequest(BMessage& request, BMessage* _reply, BString* _text)
{
	BMessage reply;
	status_t error = CloudServer().SendMessage(&request, &reply, 2000000,
		15000000);
	if (error == B_OK)
		error = reply.GetInt32("error", B_ERROR);
	if (_text != NULL) {
		*_text = reply.GetString("message", "");
		if (error != B_OK && _text->IsEmpty()) {
			*_text = B_TRANSLATE("Cloud Storage's server does not answer.");
		}
	}
	if (_reply != NULL)
		*_reply = reply;
	return error;
}


void
DrawProviderIcon(BView* view, BRect frame, const char* providerID)
{
	const BBitmap* bitmap = ProviderIconFor(providerID);
	if (bitmap == NULL)
		return;

	float side = floorf(min_c(frame.Width(), frame.Height()));
	BRect tile(0, 0, side, side);
	tile.OffsetTo(floorf(frame.left + (frame.Width() - side) / 2),
		floorf(frame.top + (frame.Height() - side) / 2));

	view->PushState();
	view->SetHighColor(255, 255, 255);
	view->FillRoundRect(tile, side / 5, side / 5);
	float inset = ceilf(side * 0.09f);
	tile.InsetBy(inset, inset);
	view->SetDrawingMode(B_OP_ALPHA);
	view->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
	view->DrawBitmap(bitmap, bitmap->Bounds(), tile, B_FILTER_BITMAP_BILINEAR);
	view->PopState();
}


BString
AccountStatusText(const BMessage& account)
{
	BString text;
	switch (account.GetInt32("state", kCloudStateIdle)) {
		case kCloudStateSigningIn:
			text = B_TRANSLATE("Signing in" B_UTF8_ELLIPSIS);
			break;
		case kCloudStateSetup:
			text = B_TRANSLATE("Ready to start");
			break;
		case kCloudStateSyncing:
		{
			int32 files = account.GetInt32("total_files", 0);
			int64 total = account.GetInt64("total_bytes", 0);
			if (files > 0 && total > 0) {
				char done[32];
				char all[32];
				BString format;
				static BStringFormat sFormat(B_TRANSLATE("{0, plural, "
					"one{Syncing # file, %done% of %all%} "
					"other{Syncing # files, %done% of %all%}}"));
				sFormat.Format(format, files);
				format.ReplaceFirst("%done%", string_for_size(
					(double)account.GetInt64("bytes", 0), done, sizeof(done)));
				format.ReplaceFirst("%all%",
					string_for_size((double)total, all, sizeof(all)));
				text = format;
			} else if (account.GetBool("first_sync", false))
				text = B_TRANSLATE("Comparing files" B_UTF8_ELLIPSIS);
			else
				text = B_TRANSLATE("Looking for changes" B_UTF8_ELLIPSIS);
			break;
		}
		case kCloudStatePaused:
			text = B_TRANSLATE("Paused");
			break;
		case kCloudStateError:
			text = B_TRANSLATE("Could not sync");
			break;
		case kCloudStateNeedsSignIn:
			text = B_TRANSLATE("Sign in again");
			break;
		case kCloudStateNeedsConfirmation:
			text = B_TRANSLATE("Waiting for you");
			break;
		case kCloudStateWaiting:
			text = B_TRANSLATE("Waiting for its turn");
			break;
		case kCloudStateNoFolder:
			text = B_TRANSLATE("Folder missing");
			break;
		case kCloudStateIdle:
		default:
			if (account.GetInt64("last_sync", 0) == 0)
				text = B_TRANSLATE("Waiting for the first sync");
			else
				text = B_TRANSLATE("Up to date");
			break;
	}
	return text;
}


rgb_color
AccountStatusColor(const BMessage& account)
{
	switch (account.GetInt32("state", kCloudStateIdle)) {
		case kCloudStateSyncing:
		case kCloudStateSigningIn:
			return (rgb_color){ 46, 123, 196, 255 };
		case kCloudStateError:
		case kCloudStateNeedsSignIn:
		case kCloudStateNoFolder:
			return (rgb_color){ 208, 62, 54, 255 };
		case kCloudStateNeedsConfirmation:
		case kCloudStateSetup:
		case kCloudStateWaiting:
			return (rgb_color){ 222, 164, 36, 255 };
		case kCloudStatePaused:
			return (rgb_color){ 140, 140, 140, 255 };
		case kCloudStateIdle:
		default:
			if (account.GetInt64("last_sync", 0) == 0)
				return (rgb_color){ 222, 164, 36, 255 };
			return (rgb_color){ 55, 168, 74, 255 };
	}
}


BString
UsageText(const BMessage& account)
{
	BString text;
	if (!account.GetBool("has_usage", false)) {
		text = B_TRANSLATE("Usage unavailable");
		return text;
	}
	char used[32];
	char total[32];
	string_for_size((double)account.GetInt64("used", 0), used, sizeof(used));
	int64 all = account.GetInt64("total", 0);
	if (all > 0) {
		string_for_size((double)all, total, sizeof(total));
		text.SetToFormat(B_TRANSLATE("%s of %s used"), used, total);
	} else
		text.SetToFormat(B_TRANSLATE("%s used"), used);
	return text;
}


BString
LastSyncText(const BMessage& account)
{
	time_t when = (time_t)account.GetInt64("last_sync", 0);
	if (when == 0)
		return B_TRANSLATE("Never");

	time_t now = time(NULL);
	struct tm today;
	struct tm day;
	localtime_r(&now, &today);
	localtime_r(&when, &day);
	BString text;
	if (today.tm_year == day.tm_year && today.tm_yday == day.tm_yday) {
		BString clock;
		BTimeFormat().Format(clock, when, B_SHORT_TIME_FORMAT);
		text.SetToFormat(B_TRANSLATE("Today at %s"), clock.String());
	} else {
		BDateTimeFormat().Format(text, when, B_MEDIUM_DATE_FORMAT,
			B_SHORT_TIME_FORMAT);
	}
	return text;
}


BString
DefaultAccountFolder(const char* name, const BMessage& state)
{
	BPath home;
	find_directory(B_USER_DIRECTORY, &home);
	BString base(home.Path());
	base << "/" << kCloudStorageFolderName << "/";

	// a file name: no slashes
	BString leaf(name);
	leaf.ReplaceAll("/", "-");
	leaf.Trim();
	if (leaf.IsEmpty())
		leaf = "Account";

	for (int32 number = 1; number < 100; number++) {
		BString folder(base);
		folder << leaf;
		if (number > 1)
			folder << " " << number;
		bool taken = false;
		BMessage account;
		for (int32 i = 0; state.FindMessage("account", i, &account) == B_OK;
				i++) {
			taken |= folder == account.GetString("folder", "");
		}
		// A folder that is there already is fine when nobody syncs it: the
		// first sync merges it with the account. A file is in the way.
		BEntry entry(folder.String());
		if (entry.Exists() && !entry.IsDirectory())
			taken = true;
		if (!taken)
			return folder;
	}
	return base << leaf;
}
