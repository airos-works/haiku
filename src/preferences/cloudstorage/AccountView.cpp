/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "AccountView.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include <Alert.h>
#include <Button.h>
#include <CardLayout.h>
#include <Catalog.h>
#include <ColumnListView.h>
#include <ColumnTypes.h>
#include <ControlLook.h>
#include <DateTimeFormat.h>
#include <LayoutBuilder.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <PopUpMenu.h>
#include <ScrollView.h>
#include <StatusBar.h>
#include <StringForSize.h>
#include <StringList.h>
#include <StringView.h>
#include <TabView.h>
#include <TextControl.h>
#include <TextView.h>
#include <Window.h>

#include <CloudStorage.h>

#include "FoldersView.h"
#include "Messages.h"
#include "Providers.h"
#include "Utilities.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "AccountView"


static const uint32 kMsgRename = 'vren';
static const uint32 kMsgMode = 'vmod';
static const uint32 kMsgSyncNow = 'vsyn';
static const uint32 kMsgPause = 'vpau';
static const uint32 kMsgProblemAction = 'vpac';
static const uint32 kMsgFoldersModified = 'vfmo';
static const uint32 kMsgFoldersApply = 'vfap';
static const uint32 kMsgFoldersRevert = 'vfrv';

enum {
	kNoticeNone = 0,
	kNoticeProgress = 1,
	kNoticeProblem = 2
};


static const char*
mode_help(int32 mode)
{
	switch (mode) {
		case kCloudSyncDownload:
			return B_TRANSLATE("New and changed files come from the cloud. "
				"Nothing is uploaded or deleted.");
		case kCloudSyncUpload:
			return B_TRANSLATE("New and changed files go to the cloud. "
				"Nothing is downloaded or deleted.");
		default:
			return B_TRANSLATE("Changes and deletions on either side are "
				"carried over to the other.");
	}
}


static const char*
activity_label(int32 kind)
{
	switch (kind) {
		case kCloudActivityDownloaded:
			return B_TRANSLATE("Downloaded");
		case kCloudActivityUploaded:
			return B_TRANSLATE("Uploaded");
		case kCloudActivityDeletedHere:
			return B_TRANSLATE("Deleted here");
		case kCloudActivityDeletedThere:
			return B_TRANSLATE("Deleted in the cloud");
		case kCloudActivityConflict:
			return B_TRANSLATE("Kept both versions");
		case kCloudActivityError:
			return B_TRANSLATE("Problem");
		case kCloudActivitySynced:
			return B_TRANSLATE("First sync complete");
		default:
			return "";
	}
}


/*!	The account's mark, its name and a line on how it is doing. */
class HeaderView : public BView {
public:
	HeaderView()
		:
		BView("header", B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE)
	{
		SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		SetLowUIColor(B_PANEL_BACKGROUND_COLOR);
		font_height height;
		be_plain_font->GetHeight(&height);
		fLine = ceilf(height.ascent + height.descent + height.leading);
		SetExplicitMinSize(BSize(fLine * 12, fLine * 2.6f));
		SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, fLine * 2.6f));
	}

	void SetAccount(const BMessage& account)
	{
		fAccount = account;
		Invalidate();
	}

	virtual void Draw(BRect updateRect)
	{
		BRect bounds = Bounds();
		BRect badge(0, 0, bounds.Height(), bounds.Height());
		DrawProviderIcon(this, badge,
			fAccount.GetString("provider", ""));

		float left = badge.right + be_control_look->DefaultItemSpacing();
		float width = bounds.right - left;

		BFont title(be_bold_font);
		title.SetSize(be_plain_font->Size() * 1.25f);
		SetFont(&title);
		font_height height;
		title.GetHeight(&height);
		SetHighUIColor(B_PANEL_TEXT_COLOR);
		BString name(fAccount.GetString("name", ""));
		TruncateString(&name, B_TRUNCATE_END, width);
		DrawString(name, BPoint(left, ceilf(height.ascent) + 1));

		SetFont(be_plain_font);
		be_plain_font->GetHeight(&height);
		float baseline = bounds.bottom - ceilf(height.descent) - 2;
		float dot = floorf(fLine * 0.5f);
		BRect circle(left, baseline - dot, left + dot, baseline);
		SetHighColor(AccountStatusColor(fAccount));
		FillEllipse(circle);
		SetHighUIColor(B_PANEL_TEXT_COLOR);

		BString status = AccountStatusText(fAccount);
		const cloud_provider* provider
			= FindCloudProvider(fAccount.GetString("provider", ""));
		if (provider != NULL
			&& strcmp(provider->name, fAccount.GetString("name", "")) != 0) {
			status << "  " B_UTF8_BULLET "  " << provider->name;
		}
		TruncateString(&status, B_TRUNCATE_END,
			width - dot - be_control_look->DefaultLabelSpacing());
		DrawString(status, BPoint(circle.right
			+ be_control_look->DefaultLabelSpacing(), baseline));
	}

private:
	BMessage	fAccount;
	float		fLine;
};


static BStringView*
make_label(const char* text)
{
	BStringView* view = new BStringView(NULL, text);
	view->SetAlignment(B_ALIGN_RIGHT);
	return view;
}


static BStringView*
make_note(const char* name, const char* text)
{
	BStringView* view = new BStringView(name, text);
	view->SetHighUIColor(B_PANEL_TEXT_COLOR, B_LIGHTEN_1_TINT);
	view->SetExplicitMinSize(BSize(0, B_SIZE_UNSET));
	view->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
	view->SetTruncation(B_TRUNCATE_END);
	return view;
}


// #pragma mark -


AccountView::AccountView()
	:
	BView("account", 0),
	fSerial(0),
	fShownSerial(-1)
{
	fHeader = new HeaderView;
	fTabs = new BTabView("tabs", B_WIDTH_FROM_LABEL);
	fTabs->SetBorder(B_NO_BORDER);
	fTabs->AddTab(_MakeOverview());
	fTabs->AddTab(_MakeFolders());
	fTabs->AddTab(_MakeActivity());

	BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.SetInsets(0)
		.Add(fHeader)
		.Add(fTabs);
}


const char*
AccountView::ID() const
{
	return fAccount.GetString("id", "");
}


void
AccountView::ShowFolders()
{
	fTabs->Select(1);
}


BView*
AccountView::_MakeOverview()
{
	BView* view = new BView(B_TRANSLATE("Overview"), 0);
	view->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);

	fName = new BTextControl("name", NULL, "", new BMessage(kMsgRename));
	fUsage = new BStatusBar("usage");
	fUsage->SetBarHeight(be_plain_font->Size() * 0.7f);
	fUsageText = new BStringView("usage text", "");
	BView* storage = new BView("storage", 0);
	fUsageCards = new BCardLayout;
	storage->SetLayout(fUsageCards);
	fUsageCards->AddView(fUsage);
	fUsageCards->AddView(fUsageText);
	fFolder = new BStringView("folder", "");
	fFolder->SetTruncation(B_TRUNCATE_MIDDLE);
	fFolder->SetExplicitMinSize(BSize(be_plain_font->Size() * 10,
		B_SIZE_UNSET));
	fFolder->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
	fOpen = new BButton("open", B_TRANSLATE("Open"),
		new BMessage(kMsgOpenFolder));
	fChange = new BButton("change", B_TRANSLATE("Change" B_UTF8_ELLIPSIS),
		new BMessage(kMsgChangeFolder));

	fModeMenu = new BPopUpMenu("mode");
	static const struct {
		int32 mode;
		const char* label;
	} kModes[] = {
		{ kCloudSyncTwoWay, B_TRANSLATE_MARK("Both ways") },
		{ kCloudSyncDownload, B_TRANSLATE_MARK("Download only") },
		{ kCloudSyncUpload, B_TRANSLATE_MARK("Upload only") }
	};
	for (size_t i = 0; i < sizeof(kModes) / sizeof(kModes[0]); i++) {
		BMessage* message = new BMessage(kMsgMode);
		message->AddInt32("mode", kModes[i].mode);
		fModeMenu->AddItem(new BMenuItem(B_TRANSLATE_NOCOLLECT(
			kModes[i].label), message));
	}
	fMode = new BMenuField("mode", NULL, fModeMenu);
	fModeHelp = make_note("mode help", "");
	// as wide as the longest of its texts: the pane shows each whole
	float helpWidth = 0;
	for (int32 mode = kCloudSyncTwoWay; mode <= kCloudSyncUpload; mode++) {
		helpWidth = max_c(helpWidth,
			be_plain_font->StringWidth(mode_help(mode)));
	}
	fModeHelp->SetExplicitMinSize(BSize(helpWidth + 4, B_SIZE_UNSET));
	fLastSync = new BStringView("last sync", "");

	// what is going on, when something is
	fProgress = new BStatusBar("progress");
	fProgress->SetBarHeight(be_plain_font->Size() * 0.9f);
	fCurrent = make_note("current", "");
	fCurrent->SetTruncation(B_TRUNCATE_MIDDLE);
	BView* progress = new BView("progress card", 0);
	BLayoutBuilder::Group<>(progress, B_VERTICAL, B_USE_SMALL_SPACING)
		.SetInsets(0)
		.Add(fProgress)
		.Add(fCurrent)
		.AddGlue();

	fProblem = new BTextView("problem");
	fProblem->MakeEditable(false);
	fProblem->MakeSelectable(true);
	fProblem->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	fProblem->SetLowUIColor(B_PANEL_BACKGROUND_COLOR);
	rgb_color textColor = ui_color(B_PANEL_TEXT_COLOR);
	fProblem->SetFontAndColor(be_plain_font, B_FONT_ALL, &textColor);
	fProblem->SetExplicitMinSize(BSize(be_plain_font->Size() * 16,
		be_plain_font->Size() * 4.5f));
	fProblemAction = new BButton("problem action", "",
		new BMessage(kMsgProblemAction));
	BView* problem = new BView("problem card", 0);
	BLayoutBuilder::Group<>(problem, B_VERTICAL, B_USE_SMALL_SPACING)
		.SetInsets(0)
		.Add(fProblem)
		.AddGroup(B_HORIZONTAL)
			.Add(fProblemAction)
			.AddGlue()
		.End();

	BView* notice = new BView("notice", 0);
	fNotice = new BCardLayout;
	notice->SetLayout(fNotice);
	fNotice->AddView(new BView("nothing", 0));
	fNotice->AddView(progress);
	fNotice->AddView(problem);
	fNotice->SetVisibleItem((int32)kNoticeNone);

	fSyncNow = new BButton("sync now", B_TRANSLATE("Sync now"),
		new BMessage(kMsgSyncNow));
	fPause = new BButton("pause", B_TRANSLATE("Pause"),
		new BMessage(kMsgPause));

	BLayoutBuilder::Group<>(view, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.SetInsets(B_USE_SMALL_INSETS, B_USE_DEFAULT_SPACING,
			B_USE_SMALL_INSETS, 0)
		.AddGrid(B_USE_DEFAULT_SPACING, B_USE_SMALL_SPACING)
			.Add(make_label(B_TRANSLATE("Account name:")), 0, 0)
			.Add(fName, 1, 0, 3)
			.Add(make_label(B_TRANSLATE("Storage:")), 0, 1)
			.Add(storage, 1, 1, 3)
			.Add(make_label(B_TRANSLATE("Local folder:")), 0, 2)
			.Add(fFolder, 1, 2)
			.Add(fOpen, 2, 2)
			.Add(fChange, 3, 2)
			.Add(make_label(B_TRANSLATE("Sync:")), 0, 3)
			.AddGroup(B_HORIZONTAL, 0, 1, 3, 3)
				.Add(fMode)
				.AddGlue()
			.End()
			.Add(fModeHelp, 1, 4, 3)
			.Add(make_label(B_TRANSLATE("Last synced:")), 0, 5)
			.Add(fLastSync, 1, 5, 3)
			.SetColumnWeight(1, 1)
		.End()
		.Add(notice)
		.AddGlue()
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(fPause)
			.Add(fSyncNow)
		.End();
	return view;
}


BView*
AccountView::_MakeFolders()
{
	BView* view = new BView(B_TRANSLATE("Folders"), 0);
	view->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);

	fFolders = new FoldersView("folders");
	fFolders->SetModificationMessage(new BMessage(kMsgFoldersModified));
	BScrollView* scroll = new BScrollView("folders scroll", fFolders, 0,
		false, true);
	fFoldersNote = make_note("folders note", B_TRANSLATE("Checked folders "
		"sync to this computer. The others stay in the cloud only."));
	fFoldersNote->SetToolTip(B_TRANSLATE("A folder that is unchecked after it "
		"has synced keeps the copy it has on this computer; that copy just "
		"does not sync any more."));
	fApply = new BButton("apply", B_TRANSLATE("Apply"),
		new BMessage(kMsgFoldersApply));
	fRevert = new BButton("revert", B_TRANSLATE("Revert"),
		new BMessage(kMsgFoldersRevert));

	BLayoutBuilder::Group<>(view, B_VERTICAL, B_USE_SMALL_SPACING)
		.SetInsets(B_USE_SMALL_INSETS, B_USE_DEFAULT_SPACING,
			B_USE_SMALL_INSETS, 0)
		.Add(fFoldersNote)
		.Add(scroll)
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(fRevert)
			.Add(fApply)
		.End();
	return view;
}


BView*
AccountView::_MakeActivity()
{
	BView* view = new BView(B_TRANSLATE("Activity"), 0);
	view->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);

	fActivity = new BColumnListView("activity", 0, B_FANCY_BORDER, false);
	// The first two columns show their texts whole: a date with a time, and
	// the longest of what can have happened.
	float em = be_plain_font->StringWidth("M");
	BString sample;
	BDateTimeFormat().Format(sample, (time_t)1798761599,
		B_SHORT_DATE_FORMAT, B_SHORT_TIME_FORMAT);
	float timeWidth = be_plain_font->StringWidth(sample) + 2 * em;
	float whatWidth = 0;
	for (int32 kind = kCloudActivityDownloaded; kind <= kCloudActivitySynced;
			kind++) {
		whatWidth = max_c(whatWidth,
			be_plain_font->StringWidth(activity_label(kind)));
	}
	whatWidth += 2 * em;
	fActivity->AddColumn(new BStringColumn(B_TRANSLATE("Time"), timeWidth,
		em * 4, em * 30, B_TRUNCATE_END), 0);
	fActivity->AddColumn(new BStringColumn(B_TRANSLATE("Action"), whatWidth,
		em * 4, em * 30, B_TRUNCATE_END), 1);
	fActivity->AddColumn(new BStringColumn(B_TRANSLATE("File"), em * 22,
		em * 6, em * 80, B_TRUNCATE_MIDDLE), 2);
	fActivity->SetSortingEnabled(false);
	fActivity->SetExplicitMinSize(BSize(em * 26, be_plain_font->Size() * 10));

	BLayoutBuilder::Group<>(view, B_VERTICAL, B_USE_SMALL_SPACING)
		.SetInsets(B_USE_SMALL_INSETS, B_USE_DEFAULT_SPACING,
			B_USE_SMALL_INSETS, 0)
		.Add(fActivity);
	return view;
}


void
AccountView::AttachedToWindow()
{
	BView::AttachedToWindow();
	SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	fName->SetTarget(this);
	fModeMenu->SetTargetForItems(this);
	fSyncNow->SetTarget(this);
	fPause->SetTarget(this);
	fProblemAction->SetTarget(this);
	fApply->SetTarget(this);
	fRevert->SetTarget(this);
	fFolders->SetTarget(this);
	// These are the window's to do: they open panels and alerts.
	fOpen->SetTarget(Window());
	fChange->SetTarget(Window());
}


void
AccountView::SetAccount(const BMessage& account, int64 serial)
{
	bool newAccount = strcmp(account.GetString("id", ""), ID()) != 0;
	fAccount = account;
	fSerial = serial;
	if (newAccount)
		fShownSerial = -1;

	fHeader->SetAccount(account);
	_UpdateOverview(newAccount);
	_UpdateFolders(newAccount);
	if (fShownSerial != fSerial)
		_UpdateActivity();
}


void
AccountView::_UpdateOverview(bool newAccount)
{
	int32 state = fAccount.GetInt32("state", kCloudStateIdle);

	// not under the user's fingers
	if (newAccount || !fName->TextView()->IsFocus())
		fName->SetText(fAccount.GetString("name", ""));

	int64 used = fAccount.GetInt64("used", 0);
	int64 total = fAccount.GetInt64("total", 0);
	bool hasUsage = fAccount.GetBool("has_usage", false);
	BString usage = UsageText(fAccount);
	if (hasUsage && total > 0) {
		fUsage->SetMaxValue(1000);
		fUsage->SetTo((float)((double)used / total * 1000), usage, "");
		fUsageCards->SetVisibleItem((int32)0);
	} else {
		fUsageText->SetText(usage);
		fUsageCards->SetVisibleItem(1);
	}

	fFolder->SetText(fAccount.GetString("folder", ""));
	fFolder->SetToolTip(fAccount.GetString("folder", ""));

	int32 mode = fAccount.GetInt32("mode", kCloudSyncTwoWay);
	BMenuItem* item = fModeMenu->ItemAt(mode);
	if (item != NULL && !item->IsMarked())
		item->SetMarked(true);
	fModeHelp->SetText(mode_help(mode));
	fLastSync->SetText(LastSyncText(fAccount));

	bool paused = fAccount.GetBool("paused", false);
	fPause->SetLabel(paused ? B_TRANSLATE("Resume") : B_TRANSLATE("Pause"));
	bool running = state != kCloudStateSigningIn && state != kCloudStateSetup;
	fPause->SetEnabled(running);
	fSyncNow->SetEnabled(running && !paused && state != kCloudStateSyncing
		&& state != kCloudStateNeedsSignIn);

	BString error(fAccount.GetString("error", ""));
	BString text;
	const char* action = NULL;
	switch (state) {
		case kCloudStateSyncing:
		{
			int64 bytes = fAccount.GetInt64("bytes", 0);
			int64 all = fAccount.GetInt64("total_bytes", 0);
			BString trailing;
			double speed = fAccount.GetDouble("speed", 0);
			if (speed > 0) {
				char buffer[32];
				trailing.SetToFormat(B_TRANSLATE("%s per second"),
					string_for_size(speed, buffer, sizeof(buffer)));
			}
			fProgress->SetMaxValue(1000);
			fProgress->SetTo(all > 0
				? (float)((double)bytes / (double)all * 1000.0) : 0,
				AccountStatusText(fAccount), trailing);
			fCurrent->SetText(fAccount.GetString("current", ""));
			fNotice->SetVisibleItem((int32)kNoticeProgress);
			return;
		}
		case kCloudStateError:
			text = B_TRANSLATE("The last sync did not go through. It is "
				"tried again at the next check.");
			action = B_TRANSLATE("Try again");
			break;
		case kCloudStateNeedsSignIn:
			text = B_TRANSLATE("The service does not accept the saved "
				"sign-in any more. Nothing syncs until you sign in again.");
			action = B_TRANSLATE("Sign in" B_UTF8_ELLIPSIS);
			break;
		case kCloudStateNeedsConfirmation:
			switch (fAccount.GetInt32("empty_side", kCloudSideNone)) {
				case kCloudSideLocal:
					text = B_TRANSLATE("All files are gone from the folder "
						"on this computer, and the cloud still has them. "
						"If you deleted them on purpose, let the sync "
						"delete them in the cloud too. If not, put files "
						"back into the folder.");
					break;
				case kCloudSideCloud:
					text = B_TRANSLATE("All files are gone from the cloud, "
						"and the folder on this computer still has them. "
						"If you deleted them on purpose, let the sync "
						"delete them on this computer too.");
					break;
				default:
					text = B_TRANSLATE("This sync would delete or replace "
						"far more files than a sync usually does. If you "
						"deleted or changed them on purpose, let it "
						"continue.");
			}
			action = B_TRANSLATE("Delete and sync");
			break;
		case kCloudStateNoFolder:
			text = B_TRANSLATE("The folder on this computer is missing, or "
				"it is not the folder that was set up. Put it back or "
				"choose another one; nothing is deleted in the cloud "
				"meanwhile.");
			action = B_TRANSLATE("Choose folder" B_UTF8_ELLIPSIS);
			break;
		case kCloudStateSetup:
			text = B_TRANSLATE("The account is signed in. Choose its "
				"folders on the Folders tab, or start with everything.");
			action = B_TRANSLATE("Start syncing");
			break;
		default:
			fNotice->SetVisibleItem((int32)kNoticeNone);
			return;
	}
	if (!error.IsEmpty() && state != kCloudStateSetup
		&& state != kCloudStateNoFolder) {
		text << "\n\n" << error;
	}
	if (text != fProblem->Text())
		fProblem->SetText(text);
	fProblemAction->SetLabel(action);
	fNotice->SetVisibleItem((int32)kNoticeProblem);
}


void
AccountView::_UpdateFolders(bool newAccount)
{
	int32 state = fAccount.GetInt32("state", kCloudStateIdle);
	bool signedIn = state != kCloudStateSigningIn
		&& state != kCloudStateNeedsSignIn;

	BStringList excluded;
	const char* path;
	for (int32 i = 0; fAccount.FindString("excluded", i, &path) == B_OK; i++)
		excluded.Add(path);

	// The tree is the user's while they change it: it is read anew for
	// another account, and when the server's list is no longer its start.
	bool reload = newAccount || fFolders->AccountID() != ID();
	if (!reload && !fFolders->IsModified()) {
		BStringList shown;
		fFolders->GetExcluded(shown);
		excluded.Sort();
		reload = shown.CountStrings() != excluded.CountStrings();
		for (int32 i = 0; !reload && i < shown.CountStrings(); i++)
			reload = shown.StringAt(i) != excluded.StringAt(i);
	}
	if (reload)
		fFolders->SetAccount(signedIn ? ID() : "", excluded);

	bool setup = state == kCloudStateSetup;
	fApply->SetLabel(setup ? B_TRANSLATE("Start syncing")
		: B_TRANSLATE("Apply"));
	fApply->SetEnabled(signedIn && (setup || fFolders->IsModified()));
	fRevert->SetEnabled(signedIn && fFolders->IsModified());
}


void
AccountView::_UpdateActivity()
{
	BMessage request(kCloudGetActivity);
	request.AddString("id", ID());
	BMessage reply;
	if (CloudRequest(request, &reply) != B_OK)
		return;
	fShownSerial = fSerial;

	fActivity->Clear();
	int32 count = 0;
	type_code type;
	reply.GetInfo("entry", &type, &count);
	// newest first, and no more than a list is good for
	for (int32 i = count - 1; i >= 0 && i >= count - 300; i--) {
		BMessage entry;
		if (reply.FindMessage("entry", i, &entry) != B_OK)
			continue;
		BString when;
		BDateTimeFormat().Format(when, (time_t)entry.GetInt64("when", 0),
			B_SHORT_DATE_FORMAT, B_SHORT_TIME_FORMAT);
		const char* what = activity_label(entry.GetInt32("kind", -1));
		BString file(entry.GetString("path", ""));
		const char* text = entry.GetString("text", "");
		if (text[0] != '\0') {
			if (!file.IsEmpty())
				file << ": ";
			file << text;
		}
		BRow* row = new BRow;
		row->SetField(new BStringField(when), 0);
		row->SetField(new BStringField(what), 1);
		row->SetField(new BStringField(file), 2);
		fActivity->AddRow(row);
	}
}


void
AccountView::_Send(BMessage& request)
{
	request.AddString("id", ID());
	BString text;
	if (CloudRequest(request, NULL, &text) != B_OK && !text.IsEmpty()) {
		BAlert* alert = new BAlert(B_TRANSLATE("Cloud Storage"), text,
			B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
		alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
		alert->Go(NULL);
	}
}


void
AccountView::_ApplyFolders()
{
	BStringList excluded;
	fFolders->GetExcluded(excluded);
	BMessage request(kCloudSetFolders);
	for (int32 i = 0; i < excluded.CountStrings(); i++)
		request.AddString("excluded", excluded.StringAt(i));
	_Send(request);
}


void
AccountView::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgRename:
		{
			BString name(fName->Text());
			name.Trim();
			if (name.IsEmpty() || name == fAccount.GetString("name", "")) {
				fName->SetText(fAccount.GetString("name", ""));
				break;
			}
			BMessage request(kCloudSetAccount);
			request.AddString("name", name);
			_Send(request);
			break;
		}

		case kMsgMode:
		{
			int32 mode = message->GetInt32("mode", kCloudSyncTwoWay);
			if (mode == fAccount.GetInt32("mode", kCloudSyncTwoWay))
				break;
			BMessage request(kCloudSetAccount);
			request.AddInt32("mode", mode);
			_Send(request);
			break;
		}

		case kMsgSyncNow:
		{
			BMessage request(kCloudSyncNow);
			_Send(request);
			break;
		}

		case kMsgPause:
		{
			BMessage request(kCloudSetAccount);
			request.AddBool("paused", !fAccount.GetBool("paused", false));
			_Send(request);
			break;
		}

		case kMsgProblemAction:
		{
			switch (fAccount.GetInt32("state", kCloudStateIdle)) {
				case kCloudStateNeedsSignIn:
				{
					BMessage signIn(kMsgSignInAgain);
					signIn.AddString("id", ID());
					Window()->PostMessage(&signIn);
					break;
				}
				case kCloudStateNeedsConfirmation:
				{
					BMessage request(kCloudAllowDeletes);
					_Send(request);
					break;
				}
				case kCloudStateNoFolder:
					Window()->PostMessage(kMsgChangeFolder);
					break;
				case kCloudStateSetup:
					_ApplyFolders();
					break;
				default:
				{
					BMessage request(kCloudSyncNow);
					_Send(request);
					break;
				}
			}
			break;
		}

		case kMsgFoldersModified:
			fApply->SetEnabled(true);
			fRevert->SetEnabled(fFolders->IsModified());
			break;

		case kMsgFoldersApply:
			_ApplyFolders();
			break;

		case kMsgFoldersRevert:
		{
			BStringList excluded;
			const char* path;
			for (int32 i = 0;
					fAccount.FindString("excluded", i, &path) == B_OK; i++) {
				excluded.Add(path);
			}
			fFolders->SetAccount(ID(), excluded);
			fRevert->SetEnabled(false);
			fApply->SetEnabled(fAccount.GetInt32("state", 0)
				== kCloudStateSetup);
			break;
		}

		default:
			BView::MessageReceived(message);
	}
}
