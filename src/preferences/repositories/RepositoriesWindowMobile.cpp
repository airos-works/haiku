/*
 * Copyright 2026, air/OS. Distributed under the MIT License.
 *
 * The touch presentation of Repositories under air/OS Mobile. Phone: the
 * repositories as a table (+ adds one by its URL); a tap pushes the
 * repository's page: name, URL, an Enabled switch and Remove. Tablet: the
 * list beside the chosen repository. The rows select the repository in the
 * desktop list and work its Enable and Disable buttons, so the view's own
 * tasks (pkgman) do the work and report their state.
 */


#include "RepositoriesWindow.h"

#include <Button.h>
#include <Catalog.h>
#include <LayoutBuilder.h>
#include <StringView.h>
#include <TextControl.h>
#include <Url.h>

#include "constants.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "RepositoriesWindow"


using namespace BMobileKit;
using namespace BPrivate::MobilePrefs;


static const uint32 kMsgMobileBack = 'mBak';
static const uint32 kMsgMobileRepo = 'mRep';
static const uint32 kMsgMobileRebuild = 'mRbd';
static const uint32 kMsgMobileToggle = 'mTgl';
static const uint32 kMsgMobileRemove = 'mRem';
static const uint32 kMsgMobileRemoveConfirmed = 'mRmc';
static const uint32 kMsgMobileAdd = 'mAdd';
static const uint32 kMsgMobileAddDone = 'mAdD';


void
RepositoriesWindow::_SetMobileView(bool mobile)
{
	if (mobile == fPresentation.IsMobile())
		return;

	if (mobile) {
		// open with the repository chosen on the desktop
		RepoRow* row = dynamic_cast<RepoRow*>(
			fView->fListView->CurrentSelection());
		fMobileRepo = row != NULL ? row->Url() : "";
		fMobileAdding = false;
		_RebuildMobile();
	} else {
		fMobileNavigation = NULL;
		fMobileList = NULL;
		fMobileDetail = NULL;
		fMobileUrl = NULL;
		fPresentation.Leave(this);
		if (RepoRow* row = _MobileRow()) {
			fView->fListView->DeselectAll();
			fView->fListView->AddToSelection(row);
			fView->fListView->ScrollTo(row);
		}
		fView->_UpdateButtons();
	}
}


void
RepositoriesWindow::FrameResized(float width, float height)
{
	BWindow::FrameResized(width, height);
	if (fPresentation.NeedsRebuild(this))
		PostMessage(kMsgMobileRebuild);
}


RepoRow*
RepositoriesWindow::_MobileRow() const
{
	if (fMobileRepo.IsEmpty())
		return NULL;
	for (int32 i = 0; i < fView->fListView->CountRows(); i++) {
		RepoRow* row = dynamic_cast<RepoRow*>(fView->fListView->RowAt(i));
		if (row != NULL && fMobileRepo == row->Url())
			return row;
	}
	return NULL;
}


// Builds the touch view for the window's size: a phone shows the list (and
// the repository on show pushed over it), a tablet the list beside it.
void
RepositoriesWindow::_RebuildMobile()
{
	float top = fMobileList != NULL ? fMobileList->Bounds().top : 0;
	fMobileNavigation = NULL;
	fMobileList = NULL;
	fMobileDetail = NULL;
	fMobileUrl = NULL;

	bool phone = IsPhone(this);
	BString shown = fMobileRepo;
	bool adding = fMobileAdding;
	if (!phone && shown.IsEmpty() && !adding) {
		RepoRow* row = dynamic_cast<RepoRow*>(fView->fListView->RowAt(0));
		if (row != NULL)
			shown = row->Url();
	}
	fMobileRepo = phone ? "" : shown;
	fMobileAdding = phone ? false : adding;
	fPresentation.Enter(this, _BuildMobileView());
	if (phone && (!shown.IsEmpty() || adding))
		_ShowMobileRepo(shown, adding);
	_UpdateMobile();
	if (fMobileList != NULL && top > 0) {
		UpdateIfNeeded();
		fMobileList->ScrollTo(0, top);
	}
}


BView*
RepositoriesWindow::_BuildMobileView()
{
	bool phone = IsPhone(this);
	SettingsPage* listPage = new SettingsPage("repositories",
		B_TRANSLATE_SYSTEM_NAME("Repositories"));
	listPage->AddTrailing(new MetalButton("add", NULL,
		new BMessage(kMsgMobileAdd), B_ROUNDED_BUTTON, B_GLYPH_ADD));
	fMobileList = listPage->SetTable();
	fMobileList->SetEmptyText(B_TRANSLATE("No repositories"));

	if (phone) {
		fMobileNavigation = new NavigationView("mobile");
		fMobileNavigation->Push(listPage);
		return fMobileNavigation;
	}

	return new SplitView("split", listPage, _BuildMobileDetail(false));
}


// The page of the repository on show, or the page that adds one.
BView*
RepositoriesWindow::_BuildMobileDetail(bool phone)
{
	if (fMobileAdding) {
		SettingsPage* page = new SettingsPage("add",
			B_TRANSLATE("Add repository"),
			phone ? B_TRANSLATE_SYSTEM_NAME("Repositories") : NULL,
			phone ? new BMessage(kMsgMobileBack) : NULL);
		page->AddTrailing(new MetalButton("done", B_TRANSLATE("Add"),
			new BMessage(kMsgMobileAddDone)));
		fMobileUrl = new BTextControl("url",
			B_TRANSLATE_COMMENT("Repository URL:", "Text box label"), "",
			new BMessage(kMsgMobileAddDone));
		BStringView* note = new BStringView("note",
			B_TRANSLATE("For example https://example.org/repo"));
		note->SetHighUIColor(B_PANEL_TEXT_COLOR, B_DARKEN_2_TINT);

		BGroupView* content = new BGroupView(B_VERTICAL);
		content->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		BLayoutBuilder::Group<>(content)
			.SetInsets(B_USE_WINDOW_SPACING)
			.Add(fMobileUrl)
			.Add(note)
			.AddGlue();
		page->SetContent(content);
		return page;
	}

	RepoRow* row = _MobileRow();
	SettingsPage* page = new SettingsPage("repository",
		row != NULL ? row->Name() : B_TRANSLATE("Repository"),
		phone ? B_TRANSLATE_SYSTEM_NAME("Repositories") : NULL,
		phone ? new BMessage(kMsgMobileBack) : NULL);
	fMobileDetail = page->SetTable();
	fMobileDetail->SetEmptyText(B_TRANSLATE("No repository selected"));
	return page;
}


void
RepositoriesWindow::_ShowMobileRepo(const char* url, bool add)
{
	if (fMobileNavigation != NULL) {
		while (fMobileNavigation->Back())
			;
		fMobileDetail = NULL;
		fMobileUrl = NULL;
		fMobileRepo = url;
		fMobileAdding = add;
		if (!fMobileRepo.IsEmpty() || add)
			fMobileNavigation->Push(_BuildMobileDetail(true));
		_UpdateMobile();
		if (fMobileUrl != NULL)
			fMobileUrl->MakeFocus(true);
		return;
	}

	SplitView* split = fPresentation.TabletSplit();
	if (split == NULL)
		return;
	fMobileRepo = url;
	fMobileAdding = add;
	if (!add && fMobileRepo.IsEmpty()) {
		RepoRow* first = dynamic_cast<RepoRow*>(fView->fListView->RowAt(0));
		if (first != NULL)
			fMobileRepo = first->Url();
	}
	fMobileUrl = NULL;
	fMobileDetail = NULL;
	split->SetDetail(_BuildMobileDetail(false));
	_UpdateMobile();
	if (fMobileUrl != NULL)
		fMobileUrl->MakeFocus(true);
}


static const char*
TaskStateLabel(RepoRow* row)
{
	switch (row->TaskState()) {
		case STATE_IN_QUEUE_WAITING:
			return B_TRANSLATE("Waiting" B_UTF8_ELLIPSIS);
		case STATE_IN_QUEUE_RUNNING:
			return row->IsEnabled() ? B_TRANSLATE("Disabling" B_UTF8_ELLIPSIS)
				: B_TRANSLATE("Enabling" B_UTF8_ELLIPSIS);
	}
	return NULL;
}


void
RepositoriesWindow::_UpdateMobile()
{
	if (!fPresentation.IsMobile())
		return;

	bool phone = fMobileNavigation != NULL;
	RepoRow* shown = _MobileRow();
	BColumnListView* list = fView->fListView;

	if (fMobileList != NULL) {
		TableRefill refill(fMobileList);
		if (list->CountRows() > 0)
			AddHeader(fMobileList, B_TRANSLATE("Repositories"));
		for (int32 i = 0; i < list->CountRows(); i++) {
			RepoRow* row = dynamic_cast<RepoRow*>(list->RowAt(i));
			if (row == NULL)
				continue;
			const char* state = TaskStateLabel(row);
			BString detail(state != NULL ? state
				: row->IsEnabled() ? B_TRANSLATE("On") : B_TRANSLATE("Off"));
			BMessage* message = new BMessage(kMsgMobileRepo);
			message->AddString("url", row->Url());
			AddRow(fMobileList, row->Name(), detail, message,
				phone ? B_ROW_CHEVRON : B_ROW_NO_ACCESSORY);
			if (!phone && row == shown && !fMobileAdding)
				HighlightRow(fMobileList, fMobileList->CountItems() - 1);
		}
		const char* status = fView->fListStatusView->Text();
		if (status != NULL && status[0] != '\0')
			AddHeader(fMobileList, status);
	}

	if (fMobileDetail == NULL)
		return;

	TableRefill refill(fMobileDetail);
	if (shown == NULL)
		return;
	TableView* table = fMobileDetail;
	AddHeader(table, B_TRANSLATE("Repository"));
	AddRow(table, B_TRANSLATE("Name"), shown->Name(), NULL);
	AddRow(table, B_TRANSLATE("URL"), shown->Url(), NULL);

	AddHeader(table, "");
	const char* state = TaskStateLabel(shown);
	if (state != NULL)
		AddRow(table, B_TRANSLATE("Enabled"), state, NULL);
	else {
		AddSwitch(table, B_TRANSLATE("Enabled"), shown->IsEnabled(),
			new BMessage(kMsgMobileToggle));
	}

	if (!shown->IsEnabled() && state == NULL) {
		AddHeader(table, "");
		TableRow* remove = AddRow(table, B_TRANSLATE("Remove repository"),
			NULL, new BMessage(kMsgMobileRemove));
		remove->SetDestructive(true);
	}
}


bool
RepositoriesWindow::_HandleMobileMessage(BMessage* message)
{
	switch (message->what) {
		case BMobileKit::B_MOBILE_VIEW_CHANGED:
			_SetMobileView(message->GetBool("mobile", false));
			return true;

		case kMsgMobileRebuild:
			if (fPresentation.NeedsRebuild(this))
				_RebuildMobile();
			return true;

		case kMsgMobileRefresh:
			_UpdateMobile();
			return true;

		case kMsgMobileBack:
			if (fMobileNavigation != NULL && fMobileNavigation->Back()) {
				fMobileDetail = NULL;
				fMobileUrl = NULL;
				fMobileRepo = "";
				fMobileAdding = false;
			}
			return true;

		case kMsgMobileRepo:
			_ShowMobileRepo(message->GetString("url", ""), false);
			return true;

		case kMsgMobileAdd:
			_ShowMobileRepo("", true);
			return true;

		case kMsgMobileAddDone:
		{
			if (fMobileUrl == NULL)
				return true;
			BString url(fMobileUrl->Text());
			url.Trim();
			if (url.IsEmpty())
				return true;
			if (!BUrl(url, true).IsValid()) {
				(new Toast(this, B_TRANSLATE_COMMENT(
					"This is not a valid URL.", "Add URL error message"),
					B_GLYPH_NONE))->Go();
				return true;
			}
			fView->AddManualRepository(url);
			_ShowMobileRepo(url, false);
			return true;
		}

		case kMsgMobileToggle:
		{
			RepoRow* row = _MobileRow();
			if (row == NULL)
				return true;
			// work the desktop Enable or Disable button for this row alone
			fView->fListView->DeselectAll();
			fView->fListView->AddToSelection(row);
			fView->_UpdateButtons();
			BMessage press(fView->fEnableButton->IsEnabled()
				? ENABLE_BUTTON_PRESSED : DISABLE_BUTTON_PRESSED);
			if (fView->fEnableButton->IsEnabled()
				|| fView->fDisableButton->IsEnabled())
				fView->MessageReceived(&press);
			_UpdateMobile();
			return true;
		}

		case kMsgMobileRemove:
		{
			RepoRow* row = _MobileRow();
			if (row == NULL)
				return true;
			BString title(B_TRANSLATE_COMMENT("Remove this repository?",
				"Removal alert confirmation message"));
			title << "\n" << row->Url();
			ActionSheet* sheet = new ActionSheet(this, title);
			sheet->AddAction(B_TRANSLATE("Remove repository"),
				BMessage(kMsgMobileRemoveConfirmed), B_ACTION_DESTRUCTIVE);
			sheet->Open();
			return true;
		}

		case kMsgMobileRemoveConfirmed:
		{
			// as the desktop Remove button does, without its alert
			RepoRow* row = _MobileRow();
			if (row == NULL || row->IsEnabled()
				|| row->TaskState() != STATE_NOT_IN_QUEUE)
				return true;
			fView->fListView->RemoveRow(row);
			delete row;
			fView->_SaveList();
			fView->_UpdateButtons();
			if (fMobileNavigation != NULL) {
				BMessage back(kMsgMobileBack);
				MessageReceived(&back);
				_UpdateMobile();
			} else
				_ShowMobileRepo("", false);
			return true;
		}
	}
	return false;
}
