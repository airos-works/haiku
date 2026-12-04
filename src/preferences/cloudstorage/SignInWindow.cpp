/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "SignInWindow.h"

#include <string.h>

#include <Alert.h>
#include <BarberPole.h>
#include <Button.h>
#include <CardLayout.h>
#include <Catalog.h>
#include <Clipboard.h>
#include <ControlLook.h>
#include <Entry.h>
#include <FilePanel.h>
#include <GridLayout.h>
#include <LayoutBuilder.h>
#include <ListView.h>
#include <Path.h>
#include <ScrollView.h>
#include <SeparatorView.h>
#include <StringList.h>
#include <StringView.h>
#include <TextControl.h>
#include <TextView.h>
#include <Url.h>

#include <CloudStorage.h>

#include "AccountListView.h"
#include "FoldersView.h"
#include "Messages.h"
#include "Providers.h"
#include "Utilities.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "SignInWindow"


static const uint32 kMsgProvider = 'spro';
static const uint32 kMsgNameModified = 'snam';
static const uint32 kMsgChooseFolder = 'schf';
static const uint32 kMsgFolderPicked = 'sfpk';
static const uint32 kMsgHelp = 'shlp';
static const uint32 kMsgSignIn = 'ssin';
static const uint32 kMsgOpenAgain = 'sopa';
static const uint32 kMsgCopyLink = 'scpl';
static const uint32 kMsgAnswer = 'sans';
static const uint32 kMsgChoice = 'scho';
static const uint32 kMsgStart = 'sstr';

enum {
	kCardChoose = 0,
	kCardWaiting = 1,
	kCardQuestion = 2,
	kCardFolders = 3
};


static BTextView*
make_text(const char* name, float lines)
{
	BTextView* view = new BTextView(name);
	view->MakeEditable(false);
	view->MakeSelectable(false);
	view->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	view->SetLowUIColor(B_PANEL_BACKGROUND_COLOR);
	rgb_color color = ui_color(B_PANEL_TEXT_COLOR);
	view->SetFontAndColor(be_plain_font, B_FONT_ALL, &color);
	view->SetExplicitMinSize(BSize(be_plain_font->Size() * 22,
		be_plain_font->Size() * 1.45f * lines));
	return view;
}


/*!	A choice rclone offers: what is sent back, and what the user reads. */
class ChoiceItem : public BStringItem {
public:
	ChoiceItem(const char* label, const char* value)
		:
		BStringItem(label),
		fValue(value)
	{
	}

	BString fValue;
};


// #pragma mark -


SignInWindow::SignInWindow(BWindow* owner, const BMessage& state,
	const char* accountID)
	:
	BWindow(BRect(0, 0, 100, 100), B_TRANSLATE("Add account"),
		B_FLOATING_WINDOW_LOOK, B_NORMAL_WINDOW_FEEL,
		B_ASYNCHRONOUS_CONTROLS | B_AUTO_UPDATE_SIZE_LIMITS | B_NOT_ZOOMABLE
			| B_CLOSE_ON_ESCAPE),
	fOwner(owner),
	fState(state),
	fAccountID(accountID != NULL ? accountID : ""),
	fAgain(accountID != NULL),
	fSigningIn(false),
	fCard(kCardChoose),
	fFields(4),
	fPanel(NULL),
	fFitter(this)
{
	SetLook(B_TITLED_WINDOW_LOOK);
	if (fAgain)
		SetTitle(B_TRANSLATE("Sign in again"));

	fCards = new BCardLayout;
	SetLayout(fCards);
	fCards->AddView(_MakeChooseCard());
	fCards->AddView(_MakeWaitingCard());
	fCards->AddView(_MakeQuestionCard());
	fCards->AddView(_MakeFoldersCard());
	_ShowCard(kCardChoose);

	if (fAgain) {
		// the account's service, and nothing else to choose
		BMessage account;
		for (int32 i = 0; state.FindMessage("account", i, &account) == B_OK;
				i++) {
			if (fAccountID != account.GetString("id", ""))
				continue;
			for (int32 j = 0; j < CountCloudProviders(); j++) {
				if (strcmp(CloudProviderAt(j)->id,
						account.GetString("provider", "")) == 0) {
					fProviders->Select(j);
				}
			}
			fName->SetText(account.GetString("name", ""));
		}
	} else {
		fProviders->Select(0);
		fProviders->MakeFocus(true);
	}
	_ProviderSelected();

	BMessage subscribe(kCloudSubscribe);
	subscribe.AddMessenger("target", BMessenger(this));
	CloudServer().SendMessage(&subscribe, (BHandler*)NULL);

	if (owner != NULL)
		CenterIn(owner->Frame());
	else
		CenterOnScreen();

	// Under the mobile shell the window fills the screen like a sheet
	fFitter.Prepare();
}


SignInWindow::~SignInWindow()
{
	fFitter.Restore();
	delete fPanel;
}


bool
SignInWindow::QuitRequested()
{
	BMessenger server(kCloudStorageServerSignature);
	if (server.IsValid()) {
		if (fSigningIn && !fAccountID.IsEmpty()) {
			BMessage cancel(kCloudCancelSignIn);
			cancel.AddString("id", fAccountID);
			server.SendMessage(&cancel, (BHandler*)NULL);
		}
		BMessage unsubscribe(kCloudUnsubscribe);
		unsubscribe.AddMessenger("target", BMessenger(this));
		server.SendMessage(&unsubscribe, (BHandler*)NULL);
	}
	return true;
}


const cloud_provider*
SignInWindow::_Provider() const
{
	ProviderItem* item = dynamic_cast<ProviderItem*>(
		fProviders->ItemAt(fProviders->CurrentSelection()));
	return item != NULL ? CloudProviderAt(item->Index()) : NULL;
}


void
SignInWindow::_ShowCard(int32 card)
{
	if (card == kCardWaiting)
		fPole->Start();
	else
		fPole->Stop();
	fCard = card;
	fCards->SetVisibleItem(card);
	switch (card) {
		case kCardChoose:
			SetDefaultButton(fSignIn);
			break;
		case kCardQuestion:
			SetDefaultButton(fContinue);
			break;
		case kCardFolders:
			SetDefaultButton(fStart);
			break;
		default:
			SetDefaultButton(NULL);
	}
}


BView*
SignInWindow::_MakeChooseCard()
{
	fProviders = new BListView("providers", B_SINGLE_SELECTION_LIST);
	for (int32 i = 0; i < CountCloudProviders(); i++)
		fProviders->AddItem(new ProviderItem(i));
	fProviders->SetSelectionMessage(new BMessage(kMsgProvider));
	BScrollView* scroll = new BScrollView("providers scroll", fProviders, 0,
		false, true);
	// every service in sight
	font_height fontHeight;
	be_plain_font->GetHeight(&fontHeight);
	float itemHeight = ceilf(fontHeight.ascent + fontHeight.descent
		+ fontHeight.leading) + 2 * be_control_look->DefaultLabelSpacing() + 1;
	scroll->SetExplicitMinSize(BSize(be_plain_font->StringWidth("M") * 13,
		itemHeight * CountCloudProviders() + 6));
	scroll->SetExplicitMaxSize(BSize(be_plain_font->StringWidth("M") * 13,
		B_SIZE_UNLIMITED));

	fServiceName = new BStringView("service name", "");
	BFont title(be_bold_font);
	title.SetSize(be_plain_font->Size() * 1.2f);
	fServiceName->SetFont(&title);
	fDescription = make_text("description", 1);
	fName = new BTextControl("name", B_TRANSLATE("Account name:"), "", NULL);
	fName->SetAlignment(B_ALIGN_RIGHT, B_ALIGN_LEFT);
	fName->SetModificationMessage(new BMessage(kMsgNameModified));
	fFolder = new BTextControl("folder", B_TRANSLATE("Local folder:"), "", NULL);
	fFolder->SetAlignment(B_ALIGN_RIGHT, B_ALIGN_LEFT);
	fFolder->SetToolTip(B_TRANSLATE("The folder on this computer that the "
		"account syncs to. A folder that has files already is merged with "
		"the account."));
	fChoose = new BButton("choose", B_TRANSLATE("Choose" B_UTF8_ELLIPSIS),
		new BMessage(kMsgChooseFolder));

	fHelp = new BButton("help", B_TRANSLATE("OAuth client setup"
		B_UTF8_ELLIPSIS), new BMessage(kMsgHelp));
	fSignIn = new BButton("sign in", B_TRANSLATE("Sign in"),
		new BMessage(kMsgSignIn));
	BButton* cancel = new BButton("cancel", B_TRANSLATE("Cancel"),
		new BMessage(B_QUIT_REQUESTED));

	BView* card = new BView("choose", 0);
	card->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	BLayoutItem* folderText = fFolder->CreateTextViewLayoutItem();
	folderText->SetExplicitAlignment(BAlignment(B_ALIGN_USE_FULL_WIDTH,
		B_ALIGN_VERTICAL_CENTER));
	BLayoutBuilder::Group<>(card, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.SetInsets(B_USE_WINDOW_INSETS)
		.AddGroup(B_HORIZONTAL, B_USE_DEFAULT_SPACING)
			.Add(scroll)
			.AddGroup(B_VERTICAL, B_USE_DEFAULT_SPACING)
				.AddGroup(B_VERTICAL, B_USE_SMALL_SPACING, 0)
					.Add(fServiceName)
					.Add(fDescription, 0)
				.End()
				.AddGrid(B_USE_DEFAULT_SPACING, B_USE_SMALL_SPACING)
					.GetLayout(&fGrid)
					.Add(fName->CreateLabelLayoutItem(), 0, 0)
					.Add(fName->CreateTextViewLayoutItem(), 1, 0, 2)
					.Add(fFolder->CreateLabelLayoutItem(), 0, 1)
					.Add(folderText, 1, 1)
					.Add(fChoose, 2, 1)
				.End()
				.AddGroup(B_HORIZONTAL)
					.Add(fHelp)
					.AddGlue()
				.End()
				.AddGlue()
			.End()
		.End()
		.Add(new BSeparatorView(B_HORIZONTAL))
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(cancel)
			.Add(fSignIn)
		.End();
	// Wide enough for any service's fields: the window keeps its size when
	// another service is chosen.
	fGrid->SetColumnWeight(1, 1);
	fGrid->SetMinColumnWidth(1, be_plain_font->StringWidth("M") * 22);
	float labelWidth = 0;
	for (int32 i = 0; i < CountCloudProviders(); i++) {
		for (const cloud_provider_field* field = CloudProviderAt(i)->fields;
				field != NULL && field->key != NULL; field++) {
			BString label(B_TRANSLATE_NOCOLLECT_ALL(field->label, "Providers",
				NULL));
			if (!field->required) {
				label.RemoveLast(":");
				label << " " << B_TRANSLATE_COMMENT("(optional):",
					"after the label of a field that may stay empty");
			}
			labelWidth = max_c(labelWidth,
				be_plain_font->StringWidth(label));
		}
	}
	fGrid->SetMinColumnWidth(0, labelWidth
		+ be_control_look->DefaultLabelSpacing());

	if (fAgain) {
		// The account is what it is: only what the service asks for.
		scroll->Hide();
		fName->SetEnabled(false);
		fFolder->Hide();
		fChoose->Hide();
	}
	return card;
}


BView*
SignInWindow::_MakeWaitingCard()
{
	fPole = new BarberPole("pole");
	fPole->SetExplicitMinSize(BSize(be_plain_font->Size() * 20,
		be_plain_font->Size() * 0.9f));
	fPole->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED,
		be_plain_font->Size() * 0.9f));
	fWaitingText = make_text("waiting", 4);
	fOpenAgain = new BButton("open again",
		B_TRANSLATE("Open the page again"), new BMessage(kMsgOpenAgain));
	fCopyLink = new BButton("copy link", B_TRANSLATE("Copy link"),
		new BMessage(kMsgCopyLink));
	fCopyLink->SetToolTip(B_TRANSLATE("The page works in any browser on "
		"this computer."));
	BButton* cancel = new BButton("cancel", B_TRANSLATE("Cancel"),
		new BMessage(B_QUIT_REQUESTED));

	BView* card = new BView("waiting", 0);
	card->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	BLayoutBuilder::Group<>(card, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.SetInsets(B_USE_WINDOW_INSETS)
		.Add(fWaitingText)
		.Add(fPole)
		.AddGlue()
		.Add(new BSeparatorView(B_HORIZONTAL))
		.AddGroup(B_HORIZONTAL)
			.Add(fOpenAgain)
			.Add(fCopyLink)
			.AddGlue()
			.Add(cancel)
		.End();
	return card;
}


BView*
SignInWindow::_MakeQuestionCard()
{
	fQuestionText = make_text("question", 4);
	fQuestionError = new BStringView("question error", "");
	fQuestionError->SetHighColor(208, 62, 54);
	fQuestionError->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
	fQuestionError->SetTruncation(B_TRUNCATE_END);
	fChoices = new BListView("choices", B_SINGLE_SELECTION_LIST);
	fChoices->SetSelectionMessage(new BMessage(kMsgChoice));
	fChoices->SetInvocationMessage(new BMessage(kMsgAnswer));
	fChoicesScroll = new BScrollView("choices scroll", fChoices, 0, false,
		true);
	fChoicesScroll->SetExplicitMinSize(BSize(B_SIZE_UNSET,
		be_plain_font->Size() * 8));
	fAnswer = new BTextControl("answer", NULL, "", new BMessage(kMsgAnswer));
	fContinue = new BButton("continue", B_TRANSLATE("Continue"),
		new BMessage(kMsgAnswer));
	BButton* cancel = new BButton("cancel", B_TRANSLATE("Cancel"),
		new BMessage(B_QUIT_REQUESTED));

	BView* card = new BView("question", 0);
	card->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	BLayoutBuilder::Group<>(card, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.SetInsets(B_USE_WINDOW_INSETS)
		.Add(fQuestionText)
		.Add(fQuestionError)
		.Add(fChoicesScroll)
		.Add(fAnswer)
		.AddGlue()
		.Add(new BSeparatorView(B_HORIZONTAL))
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(cancel)
			.Add(fContinue)
		.End();
	return card;
}


BView*
SignInWindow::_MakeFoldersCard()
{
	BStringView* heading = new BStringView("heading",
		B_TRANSLATE("Choose folders to sync"));
	BFont bold(be_bold_font);
	heading->SetFont(&bold);
	fFolders = new FoldersView("folders");
	BScrollView* scroll = new BScrollView("folders scroll", fFolders, 0,
		false, true);
	fFoldersNote = new BStringView("folders note", "");
	fFoldersNote->SetHighUIColor(B_PANEL_TEXT_COLOR, B_LIGHTEN_1_TINT);
	fFoldersNote->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
	fFoldersNote->SetTruncation(B_TRUNCATE_MIDDLE);
	fStart = new BButton("start", B_TRANSLATE("Start syncing"),
		new BMessage(kMsgStart));
	BButton* later = new BButton("later", B_TRANSLATE("Not now"),
		new BMessage(B_QUIT_REQUESTED));
	later->SetToolTip(B_TRANSLATE("The account stays signed in and starts "
		"when you say so in Cloud Storage."));

	BView* card = new BView("folders", 0);
	card->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	BLayoutBuilder::Group<>(card, B_VERTICAL, B_USE_SMALL_SPACING)
		.SetInsets(B_USE_WINDOW_INSETS)
		.Add(heading)
		.Add(new BStringView("hint", B_TRANSLATE("Unchecked folders stay in the cloud.")))
		.Add(scroll)
		.Add(fFoldersNote)
		.AddStrut(B_USE_SMALL_SPACING)
		.Add(new BSeparatorView(B_HORIZONTAL))
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(later)
			.Add(fStart)
		.End();
	return card;
}


void
SignInWindow::_ProviderSelected()
{
	const cloud_provider* provider = _Provider();
	if (provider == NULL)
		return;

	fServiceName->SetText(provider->name);
	fDescription->SetText(B_TRANSLATE_NOCOLLECT_ALL(provider->description,
		"Providers", NULL));
	if (!fAgain) {
		if (fAutoName == fName->Text()) {
			// A second account of a service needs a name of its own.
			BString name(provider->name);
			BMessage account;
			int32 same = 0;
			for (int32 i = 0;
					fState.FindMessage("account", i, &account) == B_OK; i++) {
				if (strcmp(account.GetString("provider", ""),
						provider->id) == 0) {
					same++;
				}
			}
			if (same > 0)
				name << " " << same + 1;
			fAutoName = name;
			fName->SetText(name);
		}
		if (fAutoFolder == fFolder->Text()) {
			fAutoFolder = DefaultAccountFolder(fName->Text(), fState);
			fFolder->SetText(fAutoFolder);
		}
	}

	// what this service wants to know, below the name and the folder
	fFitter.Restore();
	for (int32 i = 0; i < fFields.CountItems(); i++) {
		Field* field = fFields.ItemAt(i);
		fGrid->RemoveItem(field->label);
		fGrid->RemoveItem(field->text);
		delete field->label;
		delete field->text;
		field->control->RemoveSelf();
		delete field->control;
	}
	fFields.MakeEmpty();
	int32 row = 2;
	for (const cloud_provider_field* field = provider->fields;
			field != NULL && field->key != NULL; field++, row++) {
		BString label(B_TRANSLATE_NOCOLLECT_ALL(field->label, "Providers",
			NULL));
		if (!field->required) {
			label.RemoveLast(":");
			label << " " << B_TRANSLATE_COMMENT("(optional):",
				"after the label of a field that may stay empty");
		}
		BTextControl* control = new BTextControl(field->key, label, "", NULL);
		control->SetAlignment(B_ALIGN_RIGHT, B_ALIGN_LEFT);
		if (field->kind == kCloudFieldPassword)
			control->TextView()->HideTyping(true);
		if (field->hint != NULL) {
			control->SetToolTip(B_TRANSLATE_NOCOLLECT_ALL(field->hint,
				"Providers", NULL));
		}
		Field* entry = new Field;
		entry->key = field->key;
		entry->control = control;
		entry->label = control->CreateLabelLayoutItem();
		entry->text = control->CreateTextViewLayoutItem();
		fGrid->AddItem(entry->label, 0, row);
		fGrid->AddItem(entry->text, 1, row, 2);
		fFields.AddItem(entry);
	}
	if (provider->help_url != NULL) {
		if (fHelp->IsHidden(fHelp))
			fHelp->Show();
	} else if (!fHelp->IsHidden(fHelp))
		fHelp->Hide();

	fSignIn->SetLabel(provider->browser
		? B_TRANSLATE("Continue in browser") : B_TRANSLATE("Sign in"));
	fFitter.Update();
	if (fAgain && fFields.CountItems() > 0)
		fFields.ItemAt(0)->control->MakeFocus(true);
}


void
SignInWindow::_Fail(const char* text)
{
	fSigningIn = false;
	if (!fAgain)
		fAccountID = "";
	_ShowCard(kCardChoose);
	BAlert* alert = new BAlert(B_TRANSLATE("Sign-in"), text,
		B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
	alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
	alert->Go(NULL);
}


void
SignInWindow::_SignIn()
{
	const cloud_provider* provider = _Provider();
	if (provider == NULL || fSigningIn)
		return;

	BMessage request(fAgain ? kCloudSignIn : kCloudAddAccount);
	if (fAgain)
		request.AddString("id", fAccountID);
	else {
		request.AddString("provider", provider->id);
		request.AddString("name", fName->Text());
		request.AddString("folder", fFolder->Text());
	}
	for (int32 i = 0; i < fFields.CountItems(); i++) {
		request.AddString(fFields.ItemAt(i)->key,
			fFields.ItemAt(i)->control->Text());
	}

	// Subscribed again: a server started since the window opened (after
	// an update, or a crash) would not tell it how the sign-in went, and
	// it waited for ever. The server reads its messages in order.
	BMessage subscribe(kCloudSubscribe);
	subscribe.AddMessenger("target", BMessenger(this));
	CloudServer().SendMessage(&subscribe, (BHandler*)NULL);

	BMessage reply;
	BString text;
	if (CloudRequest(request, &reply, &text) != B_OK) {
		_Fail(text);
		return;
	}
	fAccountID = reply.GetString("id", "");
	fSigningIn = true;
	fAuthURL = "";

	BMessage account;
	account.AddString("provider", provider->id);
	_ShowWaiting(account);
}


void
SignInWindow::_ShowWaiting(const BMessage& account)
{
	const cloud_provider* provider
		= FindCloudProvider(account.GetString("provider", ""));
	if (provider == NULL)
		provider = _Provider();
	BString text;
	bool browser = provider != NULL && provider->browser;
	if (browser) {
		text.SetToFormat(B_TRANSLATE("The browser opens %s's sign-in page. "
			"Sign in there and allow access; this window goes on by itself "
			"when that is done."), provider->name);
	} else {
		text.SetToFormat(B_TRANSLATE("Signing in to %s" B_UTF8_ELLIPSIS),
			provider != NULL ? provider->name : "");
	}
	if (text != fWaitingText->Text())
		fWaitingText->SetText(text);

	fAuthURL = account.GetString("auth_url", "");
	if (browser) {
		if (fOpenAgain->IsHidden(fOpenAgain)) {
			fOpenAgain->Show();
			fCopyLink->Show();
		}
		fOpenAgain->SetEnabled(!fAuthURL.IsEmpty());
		fCopyLink->SetEnabled(!fAuthURL.IsEmpty());
	} else if (!fOpenAgain->IsHidden(fOpenAgain)) {
		fOpenAgain->Hide();
		fCopyLink->Hide();
	}
	if (fCard != kCardWaiting)
		_ShowCard(kCardWaiting);
}


void
SignInWindow::_ShowQuestion(const BMessage& question)
{
	// asked already: the user may be typing the answer
	if (fCard == kCardQuestion
		&& strcmp(fQuestion.GetString("name", ""),
			question.GetString("name", "")) == 0
		&& strcmp(fQuestion.GetString("help", ""),
			question.GetString("help", "")) == 0
		&& strcmp(fQuestion.GetString("error", ""),
			question.GetString("error", "")) == 0) {
		return;
	}
	fQuestion = question;

	fQuestionText->SetText(question.GetString("help", ""));
	fQuestionError->SetText(question.GetString("error", ""));

	while (BListItem* item = fChoices->RemoveItem((int32)0))
		delete item;
	bool confirm = question.GetBool("confirm", false);
	if (confirm) {
		fChoices->AddItem(new ChoiceItem(B_TRANSLATE("Yes"), "true"));
		fChoices->AddItem(new ChoiceItem(B_TRANSLATE("No"), "false"));
	}
	const char* value;
	for (int32 i = 0; !confirm
			&& question.FindString("choice", i, &value) == B_OK; i++) {
		BString label(question.GetString("choice_help", i, ""));
		if (label.IsEmpty())
			label = value;
		// one line: the first of rclone's description
		int32 newline = label.FindFirst('\n');
		if (newline > 0)
			label.Truncate(newline);
		fChoices->AddItem(new ChoiceItem(label, value));
	}
	bool choices = fChoices->CountItems() > 0;
	bool typed = !confirm
		&& (!choices || !question.GetBool("exclusive", false));

	if (choices == fChoicesScroll->IsHidden(fChoicesScroll)) {
		if (choices)
			fChoicesScroll->Show();
		else
			fChoicesScroll->Hide();
	}
	if (typed == fAnswer->IsHidden(fAnswer)) {
		if (typed)
			fAnswer->Show();
		else
			fAnswer->Hide();
	}
	fAnswer->TextView()->HideTyping(question.GetBool("password", false));
	fAnswer->SetText("");

	const char* fallback = question.GetString("default", "");
	for (int32 i = 0; i < fChoices->CountItems(); i++) {
		ChoiceItem* item = (ChoiceItem*)fChoices->ItemAt(i);
		if (item->fValue == fallback)
			fChoices->Select(i);
	}
	if (choices && fChoices->CurrentSelection() < 0 && !typed)
		fChoices->Select(0);

	_ShowCard(kCardQuestion);
	if (typed)
		fAnswer->MakeFocus(true);
	else
		fChoices->MakeFocus(true);
}


void
SignInWindow::_Answer()
{
	BString answer(fAnswer->Text());
	if (fAnswer->IsHidden(fAnswer) || answer.IsEmpty()) {
		ChoiceItem* item = dynamic_cast<ChoiceItem*>(
			fChoices->ItemAt(fChoices->CurrentSelection()));
		if (item != NULL)
			answer = item->fValue;
	}
	if (answer.IsEmpty() && fQuestion.GetBool("required", false))
		return;

	BMessage request(kCloudAnswer);
	request.AddString("id", fAccountID);
	request.AddString("answer", answer);
	BString text;
	if (CloudRequest(request, NULL, &text) != B_OK) {
		_Fail(text);
		return;
	}
	fQuestion.MakeEmpty();
	BMessage account;
	_ShowWaiting(account);
}


void
SignInWindow::_Start()
{
	BStringList excluded;
	fFolders->GetExcluded(excluded);
	BMessage request(kCloudSetFolders);
	request.AddString("id", fAccountID);
	for (int32 i = 0; i < excluded.CountStrings(); i++)
		request.AddString("excluded", excluded.StringAt(i));
	BString text;
	if (CloudRequest(request, NULL, &text) != B_OK) {
		BAlert* alert = new BAlert(B_TRANSLATE("Cloud Storage"), text,
			B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
		alert->Go(NULL);
		return;
	}
	PostMessage(B_QUIT_REQUESTED);
}


void
SignInWindow::_StateChanged(BMessage* state)
{
	fState = *state;
	if (fAccountID.IsEmpty() || !fSigningIn)
		return;

	if (fAccountID == state->GetString("failed_id", "")) {
		_Fail(state->GetString("failed_error", ""));
		return;
	}

	BMessage account;
	bool found = false;
	for (int32 i = 0; state->FindMessage("account", i, &account) == B_OK;
			i++) {
		if (fAccountID == account.GetString("id", "")) {
			found = true;
			break;
		}
	}
	if (!found) {
		// gone without a word: the server was told to give up
		fSigningIn = false;
		if (!fAgain)
			fAccountID = "";
		_ShowCard(kCardChoose);
		return;
	}

	int32 accountState = account.GetInt32("state", kCloudStateIdle);
	if (accountState == kCloudStateSigningIn) {
		BMessage question;
		if (account.FindMessage("question", &question) == B_OK)
			_ShowQuestion(question);
		else
			_ShowWaiting(account);
		return;
	}

	// signed in
	fSigningIn = false;
	BMessage show(kMsgShowAccount);
	show.AddString("id", fAccountID);
	fOwner.SendMessage(&show);
	if (accountState == kCloudStateSetup && !fAgain) {
		BString note;
		note.SetToFormat(B_TRANSLATE("Local folder: %s"),
			account.GetString("folder", ""));
		fFoldersNote->SetText(note);
		fFolders->SetAccount(fAccountID, BStringList());
		_ShowCard(kCardFolders);
		Activate();
		return;
	}
	PostMessage(B_QUIT_REQUESTED);
}


void
SignInWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case BMobileKit::B_MOBILE_VIEW_CHANGED:
			fFitter.Set(message->GetBool("mobile", false));
			break;

		case kCloudStateChanged:
			_StateChanged(message);
			break;

		case kMsgProvider:
			if (fProviders->CurrentSelection() < 0)
				break;
			_ProviderSelected();
			break;

		case kMsgNameModified:
			// the folder follows the name until the user gives it one
			if (!fAgain && fAutoFolder == fFolder->Text()) {
				fAutoFolder = DefaultAccountFolder(fName->Text(), fState);
				fFolder->SetText(fAutoFolder);
			}
			break;

		case kMsgChooseFolder:
		{
			if (fPanel == NULL) {
				fPanel = new BFilePanel(B_OPEN_PANEL, new BMessenger(this),
					NULL, B_DIRECTORY_NODE, false,
					new BMessage(kMsgFolderPicked), NULL, true);
				fPanel->SetButtonLabel(B_DEFAULT_BUTTON,
					B_TRANSLATE("Choose"));
				fPanel->Window()->SetTitle(B_TRANSLATE("Folder to sync to"));
			}
			fPanel->Show();
			break;
		}

		case kMsgFolderPicked:
		{
			entry_ref ref;
			if (message->FindRef("refs", &ref) == B_OK) {
				BPath path(&ref);
				fFolder->SetText(path.Path());
			}
			break;
		}

		case kMsgHelp:
		{
			const cloud_provider* provider = _Provider();
			if (provider != NULL && provider->help_url != NULL) {
				BUrl url(provider->help_url, true);
				url.OpenWithPreferredApplication(false);
			}
			break;
		}

		case kMsgSignIn:
			_SignIn();
			break;

		case kMsgOpenAgain:
			if (!fAuthURL.IsEmpty()) {
				BUrl url(fAuthURL.String(), true);
				url.OpenWithPreferredApplication(false);
			}
			break;

		case kMsgCopyLink:
			if (!fAuthURL.IsEmpty() && be_clipboard->Lock()) {
				be_clipboard->Clear();
				be_clipboard->Data()->AddData("text/plain", B_MIME_TYPE,
					fAuthURL.String(), fAuthURL.Length());
				be_clipboard->Commit();
				be_clipboard->Unlock();
			}
			break;

		case kMsgChoice:
			// a choice in place of what was typed
			if (fChoices->CurrentSelection() >= 0 && !fAnswer->IsHidden(fAnswer))
				fAnswer->SetText("");
			break;

		case kMsgAnswer:
			_Answer();
			break;

		case kMsgStart:
			_Start();
			break;

		default:
			BWindow::MessageReceived(message);
	}
}
