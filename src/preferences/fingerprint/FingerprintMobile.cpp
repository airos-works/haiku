/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


/*!	The touch layout of Fingerprint preferences in air/OS Mobile, after the
	iPhone's Touch ID settings: the enrolled fingers as rows (a page each, to
	rename or delete it), "Add a Fingerprint…" choosing a finger and then a
	page that follows the eight touches, a page to test a finger, and what
	the fingerprints are used for. It drives the same requests as the desktop
	window (FingerprintPreferences.cpp).
*/


#include <Application.h>
#include <Bitmap.h>
#include <Button.h>
#include <Catalog.h>
#include <IconUtils.h>
#include <Resources.h>
#include <SpaceLayoutItem.h>
#include <DateFormat.h>
#include <LayoutBuilder.h>
#include <StringView.h>
#include <TextControl.h>
#include <TextView.h>

#include <string.h>

#include "FingerprintWindow.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Fingerprint"


using namespace BMobileKit::Settings;


static const uint32 kMobileOpen = 'fmOp';		// "page", "title"
static const uint32 kMobilePrint = 'fmPr';		// "id"
static const uint32 kMobileEnroll = 'fmEn';		// "finger", "again"
static const uint32 kMobileOpenTest = 'fmOT';
static const uint32 kMobileTest = 'fmTs';
static const uint32 kMobileCancel = 'fmCn';
static const uint32 kMobileDone = 'fmDn';
static const uint32 kMobileEdit = 'fmEd';
static const uint32 kMobileAskRemove = 'fmAR';	// "id"
static const uint32 kMobileRemove = 'fmRm';		// "id"
static const uint32 kMobileRename = 'fmRn';		// "id"

static const char* kPrintPage = "print:";


// The fingers in the order the desktop's menu has them: the right index
// finger first, the most used.
static void
get_finger_order(int32* fingers)
{
	int32 count = 0;
	fingers[count++] = B_FINGER_RIGHT_INDEX;
	for (int32 finger = B_FINGER_LEFT_THUMB; finger <= B_FINGER_RIGHT_LITTLE;
			finger++) {
		if (finger != B_FINGER_RIGHT_INDEX)
			fingers[count++] = finger;
	}
}


static BString
print_name(const PrintInfo& print)
{
	return print.name.IsEmpty() ? BString(finger_label(print.finger))
		: print.name;
}


static BString
added_date(const PrintInfo& print)
{
	BString date;
	BDateFormat().Format(date, print.created, B_MEDIUM_DATE_FORMAT);
	return date;
}


// The navigator, telling the window when a page is left with its Back
// button: a running request is cancelled, a new name is kept.
class FingerprintNavigator : public ListNavigator {
public:
	FingerprintNavigator(FingerprintWindow* window)
		:
		ListNavigator("mobile", true),
		fWindow(window)
	{
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what == B_MOBILE_PAGE_BACK) {
			ListPage* page = NULL;
			if (message->FindPointer("page", (void**)&page) == B_OK
				&& page != NULL) {
				fWindow->LeavingPage(page);
			}
		}
		ListNavigator::MessageReceived(message);
	}

private:
	FingerprintWindow* fWindow;
};


// The page that follows the reader: the fingerprint glyph (it fills in as
// an enrollment's touches are taken), what to do, and a button for what
// comes next.
class ActivityPage : public ListPage {
public:
	ActivityPage(bool enroll, int32 finger, BView* content)
		:
		ListPage("activity", "", content),
		fEnroll(enroll),
		fFinger(finger),
		fStarted(false)
	{
		_UpdateTitle();
		fCancel = new MetalButton("cancel", B_TRANSLATE("Cancel"),
			new BMessage(kMobileCancel));
		AddBarView(fCancel);
		fCancel->Parent()->Hide();

		fGlyph = dynamic_cast<FingerprintView*>(content->FindView(
			"fingerprint"));
		fHeadline = dynamic_cast<BStringView*>(content->FindView("headline"));
		fText = dynamic_cast<BTextView*>(content->FindView("text"));
		fAction = dynamic_cast<BButton*>(content->FindView("action"));
	}

	static BView* MakeContent()
	{
		BGroupView* content = new BGroupView("activity content", B_VERTICAL,
			B_USE_DEFAULT_SPACING);
		content->SetViewUIColor(B_LIST_BACKGROUND_COLOR);

		FingerprintView* glyph = new FingerprintView(
			floorf(TargetSize() * 3.4f));
		glyph->SetViewUIColor(B_LIST_BACKGROUND_COLOR);

		BStringView* headline = new BStringView("headline", "");
		BFont font(be_bold_font);
		font.SetSize(ceilf(be_plain_font->Size() * 1.5f));
		headline->SetFont(&font);
		headline->SetAlignment(B_ALIGN_CENTER);
		headline->SetHighUIColor(B_LIST_ITEM_TEXT_COLOR);
		headline->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));

		BTextView* text = new BTextView("text");
		text->MakeEditable(false);
		text->MakeSelectable(false);
		text->SetWordWrap(true);
		text->SetAlignment(B_ALIGN_CENTER);
		text->SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		text->SetLowUIColor(B_LIST_BACKGROUND_COLOR);
		BFont plain(be_plain_font);
		plain.SetSize(ceilf(be_plain_font->Size() * 1.1f));
		rgb_color color = ui_color(B_LIST_ITEM_TEXT_COLOR);
		text->SetFontAndColor(&plain, B_FONT_ALL, &color);
		font_height height;
		plain.GetHeight(&height);
		float lines = ceilf((height.ascent + height.descent + height.leading)
			* 3.2f);
		text->SetExplicitMinSize(BSize(TargetSize() * 4, lines));
		text->SetExplicitMaxSize(BSize(TargetSize() * 9, lines));

		// (a MetalButton is drawn for a bar: off one it sits on a grey plate)
		BButton* action = BMobileKit::Action("action", "", NULL);
		action->SetExplicitMinSize(BSize(TargetSize() * 4.5f,
			TargetSize()));
		action->SetExplicitMaxSize(BSize(TargetSize() * 7, TargetSize()));

		BGroupLayout* actionRow;
		BLayoutBuilder::Group<>(content)
			.SetInsets(B_USE_WINDOW_SPACING)
			.AddGlue(1)
			.AddGroup(B_HORIZONTAL, 0)
				.AddGlue()
				.Add(glyph)
				.AddGlue()
			.End()
			.AddStrut(be_plain_font->Size())
			.Add(headline)
			.AddGroup(B_HORIZONTAL, 0)
				.AddGlue()
				.Add(text, 3)
				.AddGlue()
			.End()
			.AddGroup(B_HORIZONTAL, 0)
				.GetLayout(&actionRow)
				.AddGlue()
				.Add(action)
				.AddGlue()
			.End()
			.AddGlue(2);
		// (the same room without the button: nothing moves)
		actionRow->SetExplicitMinSize(BSize(B_SIZE_UNSET, TargetSize()));
		return content;
	}

	bool IsEnroll() const { return fEnroll; }
	int32 Finger() const { return fFinger; }
	bool Started() const { return fStarted; }

	void Start(bool enroll, int32 finger)
	{
		fEnroll = enroll;
		fFinger = finger;
		fStarted = true;
		_UpdateTitle();
	}

	void Display(const char* headline, const char* text,
		FingerprintView::state state, int32 done, int32 total, bool running)
	{
		fHeadline->SetText(headline);
		if (strcmp(fText->Text(), text) != 0)
			fText->SetText(text);
		fGlyph->SetState(state);
		fGlyph->SetProgress(done, total);
		// (the group at the end of the bar: hidden, it takes no room)
		BView* end = fCancel->Parent();
		if (running == end->IsHidden(end))
			running ? end->Show() : end->Hide();
	}

	// The button under the text: label and message, or none.
	void SetAction(const char* label, BMessage* message)
	{
		if (message == NULL) {
			if (!fAction->IsHidden(fAction))
				fAction->Hide();
			return;
		}
		fAction->SetLabel(label);
		fAction->SetMessage(message);
		if (Window() != NULL)
			fAction->SetTarget(Window());
		if (fAction->IsHidden(fAction))
			fAction->Show();
	}

	virtual void AttachedToWindow()
	{
		ListPage::AttachedToWindow();
		fCancel->SetTarget(Window());
		fAction->SetTarget(Window());
	}

private:
	void _UpdateTitle()
	{
		SetTitle(fEnroll ? finger_label(fFinger) : B_TRANSLATE("Test"));
	}

	bool fEnroll;
	int32 fFinger;
	bool fStarted;
	FingerprintView* fGlyph;
	BStringView* fHeadline;
	BTextView* fText;
	BButton* fAction;
	MetalButton* fCancel;
};


void
FingerprintWindow::_BuildMobile()
{
	fMobile = new FingerprintNavigator(this);
	ListPage* root = new ListPage("root", B_TRANSLATE_SYSTEM_NAME("Fingerprint"));
	MetalButton* edit = new MetalButton("edit", B_TRANSLATE("Edit"),
		new BMessage(kMobileEdit));
	root->AddBarView(edit);
	fMobile->SetRoot(root);
	// a tablet shows the test page next to the list
	fMobile->SetDefaultDetail([this]() {
		return _NewActivityPage(false, 0);
	});
	fMobile->Hide();

	// the rows of the prints show the panel's icon
	size_t size = 0;
	const void* data = BApplication::AppResources() != NULL
		? BApplication::AppResources()->LoadResource(B_VECTOR_ICON_TYPE,
			"BEOS:ICON", &size) : NULL;
	if (data != NULL) {
		int32 side = (int32)ceilf(be_plain_font->Size() * 2.2f);
		fPrintIcon = new BBitmap(BRect(0, 0, side - 1, side - 1), B_RGBA32);
		if (BIconUtils::GetVectorIcon((const uint8*)data, size, fPrintIcon)
				!= B_OK) {
			delete fPrintIcon;
			fPrintIcon = NULL;
		}
	}
}


void
FingerprintWindow::_SetMobileView(bool mobile)
{
	if (!fPresentation.Set(this, fMobile, mobile))
		return;
	if (mobile) {
		fMobile->Root()->Table()->SetEditing(false);
		fMobile->PopToRoot();
		_RefreshMobile();
	}
}


ActivityPage*
FingerprintWindow::_NewActivityPage(bool enroll, int32 finger)
{
	ActivityPage* page = new ActivityPage(enroll, finger,
		ActivityPage::MakeContent());
	_UpdateActivityPage(page);
	return page;
}


ActivityPage*
FingerprintWindow::_ActivityPage()
{
	if (fMobile == NULL)
		return NULL;
	return dynamic_cast<ActivityPage*>(fMobile->FindPage("activity"));
}


void
FingerprintWindow::_UpdateActivityPage(ActivityPage* page)
{
	if (page == NULL)
		return;

	bool running = fRequest >= 0;
	if (running) {
		// (also a request started on the desktop, or before a rotation)
		bool enroll = fRequestWhat == B_FINGERPRINT_ENROLL;
		if (!page->Started() || page->IsEnroll() != enroll)
			page->Start(enroll, fRequestFinger);
		const char* headline = !enroll ? B_TRANSLATE("Touch the reader")
			: fProgressDone == 0 ? B_TRANSLATE("Place your finger")
			: B_TRANSLATE("Lift and touch again");
		page->Display(headline, fActivityText, fActivityState, fProgressDone,
			fProgressTotal, true);
		page->SetAction(NULL, NULL);
		return;
	}

	if (page->Started()) {
		bool enroll = page->IsEnroll();
		const char* headline;
		if (fActivityState == FingerprintView::kMatched) {
			headline = enroll ? B_TRANSLATE("Fingerprint added")
				: B_TRANSLATE("Recognized");
		} else if (fActivityState == FingerprintView::kFailed) {
			headline = enroll ? B_TRANSLATE("Not added")
				: B_TRANSLATE("Not recognized");
		} else
			headline = B_TRANSLATE("Cancelled");
		// (the headline says it already)
		const char* text = fActivityText;
		if (fActivityState == FingerprintView::kIdle)
			text = "";
		else if (enroll && fActivityState == FingerprintView::kMatched) {
			text = B_TRANSLATE("It can confirm sign-ins with a touch of the "
				"reader now.");
		}
		page->Display(headline, text, fActivityState, 0, 0, false);

		if (enroll && fActivityState == FingerprintView::kMatched)
			page->SetAction(B_TRANSLATE("Done"), new BMessage(kMobileDone));
		else if (enroll) {
			BMessage* again = new BMessage(kMobileEnroll);
			again->AddInt32("finger", page->Finger());
			again->AddBool("again", true);
			page->SetAction(B_TRANSLATE("Try again"), again);
		} else if (fAvailable && !fPrints.empty()) {
			page->SetAction(B_TRANSLATE("Test again"),
				new BMessage(kMobileTest));
		} else
			page->SetAction(NULL, NULL);
		return;
	}

	if (!fAvailable) {
		page->SetTitle(B_TRANSLATE("Fingerprint reader"));
		page->Display(B_TRANSLATE("No fingerprint reader"),
			B_TRANSLATE("Fingerprints can be added when the computer has a "
				"fingerprint reader."),
			FingerprintView::kIdle, 0, 0, false);
		page->SetAction(NULL, NULL);
	} else if (fPrints.empty()) {
		page->SetTitle(B_TRANSLATE("Fingerprints"));
		page->Display(B_TRANSLATE("No fingerprints yet"),
			B_TRANSLATE("Add a fingerprint to confirm sign-ins with a touch "
				"of the reader."),
			FingerprintView::kIdle, 0, 0, false);
		BMessage* add = new BMessage(kMobileOpen);
		add->AddString("page", "add");
		add->AddString("title", B_TRANSLATE("Add Fingerprint"));
		page->SetAction(B_TRANSLATE("Add a fingerprint"), add);
	} else {
		page->SetTitle(B_TRANSLATE("Test"));
		page->Display(B_TRANSLATE("Test a fingerprint"),
			B_TRANSLATE("Tap Test, then touch the reader: it says which "
				"finger it recognized."),
			FingerprintView::kIdle, 0, 0, false);
		page->SetAction(B_TRANSLATE("Test"), new BMessage(kMobileTest));
	}
}


void
FingerprintWindow::_RefreshMobile()
{
	if (fMobile == NULL || !fPresentation.IsMobile())
		return;

	ListPage* root = fMobile->Root();
	if (BView* edit = root->FindView("edit")) {
		// (the group at the end of the bar: hidden, it takes no room)
		BView* end = edit->Parent();
		bool shown = !fPrints.empty() && fRequest < 0;
		if (!shown)
			root->Table()->SetEditing(false);
		if (shown == end->IsHidden(end))
			shown ? end->Show() : end->Hide();
	}

	std::vector<ListPage*> gone;
	fMobile->ForEachPage([&](ListPage* page) {
		if (ActivityPage* activity = dynamic_cast<ActivityPage*>(page)) {
			_UpdateActivityPage(activity);
			return;
		}
		BString id(page->Id());
		if (id.StartsWith(kPrintPage)
			&& _FindPrint(id.String() + strlen(kPrintPage)) == NULL) {
			gone.push_back(page);
			return;
		}
		_BuildPage(page);
	});
	// the pages of prints that were removed: back from them, the last first
	for (size_t i = gone.size(); i-- > 0;)
		fMobile->Back(gone[i]);
}


void
FingerprintWindow::_BuildPage(ListPage* page)
{
	TableView* table = page->Table();
	if (table == NULL)
		return;
	table->RemoveRows();
	bool busy = fRequest >= 0;

	if (page->Is("root")) {
		if (fAvailable) {
			AddHeader(table, B_TRANSLATE("Fingerprints"));
			for (size_t i = 0; i < fPrints.size(); i++) {
				const PrintInfo& print = fPrints[i];
				BString name = print_name(print);
				BString detail;
				if (name != finger_label(print.finger)) {
					detail.SetToFormat(B_TRANSLATE("%s, added %s"),
						finger_label(print.finger),
						added_date(print).String());
				} else {
					detail.SetToFormat(B_TRANSLATE("Added %s"),
						added_date(print).String());
				}
				BMessage* open = new BMessage(kMobilePrint);
				open->AddString("id", print.id);
				TableRow* row = AddLinkRow(table, name, detail, open);
				row->SetIcon(fPrintIcon);
				BMessage* remove = new BMessage(kMobileAskRemove);
				remove->AddString("id", print.id);
				row->SetDeleteMessage(remove);
			}

			int32 free = 0;
			for (int32 finger = B_FINGER_LEFT_THUMB;
					finger <= B_FINGER_RIGHT_LITTLE; finger++) {
				if (fEnrolled[finger] == 0)
					free++;
			}
			if (free > 0) {
				BMessage* add = NULL;
				if (!busy) {
					add = new BMessage(kMobileOpen);
					add->AddString("page", "add");
					add->AddString("title", B_TRANSLATE("Add Fingerprint"));
				}
				TableRow* row = AddLinkRow(table,
					B_TRANSLATE("Add a fingerprint" B_UTF8_ELLIPSIS),
					busy ? B_TRANSLATE("The reader is busy") : NULL, add);
				row->SetGlyph(B_GLYPH_ADD);
			}

			if (!fPrints.empty()) {
				TableRow* row = AddLinkRow(table,
					B_TRANSLATE("Test a fingerprint"),
					busy ? B_TRANSLATE("The reader is busy")
						: B_TRANSLATE("See which finger the reader "
							"recognizes"),
					busy ? NULL : new BMessage(kMobileOpenTest));
				row->SetGlyph(B_GLYPH_CHECK);
			}
		} else {
			AddHeader(table, B_TRANSLATE("Fingerprint reader"));
			TableRow* row = AddLinkRow(table,
				B_TRANSLATE("No fingerprint reader was found"),
				B_TRANSLATE("Fingerprints can be added when there is one"),
				NULL);
			row->SetGlyph(B_GLYPH_LOCK);
		}

		// (fingerprint_server has no setting per use: whoever asks gets
		// the reader, so these say what asks rather than switch it)
		AddHeader(table, B_TRANSLATE("Use fingerprint for"));
		TableRow* row = AddLinkRow(table, B_TRANSLATE("Passkeys in Summit"),
			B_TRANSLATE("Signing in to websites and 1Password"), NULL);
		row->SetGlyph(B_GLYPH_GLOBE);
		row = AddLinkRow(table, B_TRANSLATE("Applications that ask"),
			B_TRANSLATE("Each says who asks and why"), NULL);
		row->SetGlyph(B_GLYPH_LOCK);

		if (fAvailable) {
			AddHeader(table, B_TRANSLATE("Fingerprint reader"));
			AddLinkRow(table, fReaderName,
				B_TRANSLATE("The prints stay on the reader"), NULL);
		}
		return;
	}

	if (page->Is("add")) {
		AddHeader(table, B_TRANSLATE("Choose a finger"));
		int32 fingers[B_FINGER_RIGHT_LITTLE];
		get_finger_order(fingers);
		for (int32 i = 0; i < B_FINGER_RIGHT_LITTLE; i++) {
			int32 finger = fingers[i];
			if (fEnrolled[finger] > 0) {
				TableRow* row = AddLinkRow(table, finger_label(finger),
					B_TRANSLATE("Added already"), NULL);
				row->SetAccessory(B_ROW_CHECK);
				continue;
			}
			BMessage* message = new BMessage(kMobileEnroll);
			message->AddInt32("finger", finger);
			AddLinkRow(table, finger_label(finger), NULL,
				busy ? NULL : message);
			if (busy)
				delete message;
		}
		return;
	}

	BString id(page->Id());
	if (!id.StartsWith(kPrintPage))
		return;
	const PrintInfo* print = _FindPrint(id.String() + strlen(kPrintPage));
	if (print == NULL)
		return;

	BString name = print_name(*print);
	page->SetTitle(name);
	BTextControl* field = dynamic_cast<BTextControl*>(page->FindView("name"));
	if (field != NULL && !field->TextView()->IsFocus()
		&& name != field->Text()) {
		field->SetText(name);
	}

	AddHeader(table, B_TRANSLATE("Fingerprint"));
	AddLinkRow(table, B_TRANSLATE("Finger"), finger_label(print->finger), NULL);
	AddLinkRow(table, B_TRANSLATE("Added"), added_date(*print), NULL);
	AddHeader(table, "");
	BMessage* remove = new BMessage(kMobileAskRemove);
	remove->AddString("id", print->id);
	TableRow* row = AddLinkRow(table, B_TRANSLATE("Delete fingerprint"), NULL,
		remove, B_ROW_NO_ACCESSORY);
	row->SetDestructive(true);
}


void
FingerprintWindow::_AskRemove(const char* id)
{
	const PrintInfo* print = _FindPrint(id);
	if (print == NULL)
		return;
	BString text;
	text.SetToFormat(B_TRANSLATE("Remove the fingerprint of the %s? "
		"It can no longer be used to make sure that it is you."),
		finger_label(print->finger));
	ActionSheet* sheet = new ActionSheet(this, text);
	BMessage remove(kMobileRemove);
	remove.AddString("id", id);
	sheet->AddAction(B_TRANSLATE("Delete fingerprint"), remove,
		B_ACTION_DESTRUCTIVE);
	sheet->Open();
}


void
FingerprintWindow::_Rename(const char* id, const char* name)
{
	const PrintInfo* print = _FindPrint(id);
	if (print == NULL)
		return;
	BString newName(name);
	newName.Trim();
	if (newName.IsEmpty())
		newName = finger_label(print->finger);
	if (newName == print_name(*print))
		return;

	BMessage request(B_FINGERPRINT_RENAME_PRINT);
	request.AddString("id", id);
	request.AddString("name", newName);
	BMessage reply;
	status_t status = _Send(request, reply);
	if (status != B_OK)
		BMobileKit::ShowToast(this, result_text(status), B_GLYPH_STOP);
	_Refresh();
}


void
FingerprintWindow::LeavingPage(ListPage* page)
{
	BString id(page->Id());
	if (page->Is("activity"))
		_Cancel();
	else if (id.StartsWith(kPrintPage)) {
		// a name typed and not entered yet
		BTextControl* field = dynamic_cast<BTextControl*>(
			page->FindView("name"));
		if (field != NULL)
			_Rename(id.String() + strlen(kPrintPage), field->Text());
	}
}


bool
FingerprintWindow::_MobileMessage(BMessage* message)
{
	switch (message->what) {
		case BMobileKit::B_MOBILE_VIEW_CHANGED:
			_SetMobileView(message->GetBool("mobile", false));
			return true;

		case kMobileOpen:
		{
			// (on a tablet it replaces the section on the right)
			ListPage* page = new ListPage(message->GetString("page", ""),
				message->GetString("title", ""));
			fMobile->Push(page, fMobile->Root());
			_BuildPage(page);
			return true;
		}

		case kMobilePrint:
		{
			const PrintInfo* print = _FindPrint(message->GetString("id", ""));
			if (print == NULL)
				return true;
			BString id(kPrintPage);
			id << print->id;

			BMessage* rename = new BMessage(kMobileRename);
			rename->AddString("id", print->id);
			BTextControl* field = TouchTarget(new BTextControl("name",
				B_TRANSLATE("Name"), print_name(*print), rename));
			field->SetViewUIColor(B_LIST_BACKGROUND_COLOR);
			field->SetLowUIColor(B_LIST_BACKGROUND_COLOR);
			// the text in the middle of the touch-sized field
			font_height height;
			field->TextView()->GetFontHeight(&height);
			float inset = floorf((TargetSize() - 6 - height.ascent
				- height.descent) / 2);
			if (inset > 2)
				field->TextView()->SetInsets(3, inset, 3, inset);
			TableView* table = new TableView("table");
			BGroupView* content = new BGroupView("print content",
				B_VERTICAL, 0);
			content->SetViewUIColor(B_LIST_BACKGROUND_COLOR);
			BLayoutBuilder::Group<>(content)
				.AddGroup(B_VERTICAL)
					.SetInsets(B_USE_WINDOW_SPACING)
					.Add(field)
				.End()
				.Add(Scroll("scroll", table), 1);
			ListPage* page = new ListPage(id, print_name(*print), content, table);
			fMobile->Push(page, fMobile->Root());
			_BuildPage(page);
			return true;
		}

		case kMobileOpenTest:
		{
			if (fRequest >= 0)
				return true;
			ActivityPage* page = _NewActivityPage(false, 0);
			fMobile->Push(page, fMobile->Root());
			page->Start(false, 0);
			_Test();
			_UpdateActivityPage(page);
			return true;
		}

		case kMobileTest:
		{
			ActivityPage* page = _ActivityPage();
			if (fRequest >= 0 || page == NULL)
				return true;
			page->Start(false, 0);
			_Test();
			_UpdateActivityPage(page);
			return true;
		}

		case kMobileEnroll:
		{
			if (fRequest >= 0)
				return true;
			int32 finger = message->GetInt32("finger", 0);
			ActivityPage* page = _ActivityPage();
			if (!message->GetBool("again", false) || page == NULL) {
				page = _NewActivityPage(true, finger);
				fMobile->Push(page, fMobile->TopPage());
			}
			page->Start(true, finger);
			_Enroll(finger);
			_UpdateActivityPage(page);
			return true;
		}

		case kMobileCancel:
			_Cancel();
			return true;

		case kMobileDone:
			fMobile->PopToRoot();
			_RefreshMobile();
			return true;

		case kMobileEdit:
		{
			ListPage* root = fMobile->Root();
			bool editing = !root->Table()->IsEditing();
			root->Table()->SetEditing(editing);
			if (MetalButton* edit = dynamic_cast<MetalButton*>(
					root->FindView("edit"))) {
				edit->SetLabel(editing ? B_TRANSLATE("Done")
					: B_TRANSLATE("Edit"));
			}
			return true;
		}

		case kMobileAskRemove:
			_AskRemove(message->GetString("id", ""));
			return true;

		case kMobileRemove:
			fMobile->Root()->Table()->SetEditing(false);
			if (MetalButton* edit = dynamic_cast<MetalButton*>(
					fMobile->Root()->FindView("edit"))) {
				edit->SetLabel(B_TRANSLATE("Edit"));
			}
			_Remove(message->GetString("id", ""));
			return true;

		case kMobileRename:
		{
			// (the page of the print, if it is still there: the field also
			// sends this when it goes away with its page)
			BString id(kPrintPage);
			id << message->GetString("id", "");
			ListPage* page = fMobile->FindPage(id);
			BTextControl* field = page != NULL
				? dynamic_cast<BTextControl*>(page->FindView("name")) : NULL;
			if (field != NULL)
				_Rename(message->GetString("id", ""), field->Text());
			return true;
		}
	}
	return false;
}
