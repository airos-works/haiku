/* Copyright 2026 air/OS contributors. Distributed under the MIT License. */
#include <Application.h>
#include <Button.h>
#include <Catalog.h>
#include <CheckBox.h>
#include <Clipboard.h>
#include <LayoutBuilder.h>
#include <MessageRunner.h>
#include <Roster.h>
#include <ScrollView.h>
#include <StringView.h>
#include <TextView.h>
#include <Window.h>

#include <MCPServer.h>
#include <MobileKit.h>
#include <MobileKit.h>

#include <string.h>

#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "MCPWindow"

static const uint32 kToggle = 'mtog';
static const uint32 kToggleUI = 'mtui';
static const uint32 kRefresh = 'mref';
static const uint32 kCopy = 'mcop';
static const uint32 kMobileToggle = 'mmtg';
static const uint32 kMobileToggleUI = 'mmtu';


class MCPWindow;


/*!	The touch presentation: the two switches, the status and the connection
	details, read from the desktop controls that _Update() keeps current.
*/
class MCPMobilePage : public BMobileKit::Settings::ModelPage {
public:
	MCPMobilePage(MCPWindow* window);

	virtual void Refresh();
	virtual void MessageReceived(BMessage* message);

private:
	MCPWindow* fWindow;
	BMobileKit::TableView* fTable;
};


class MCPWindow : public BWindow {
public:
	MCPWindow()
		:
		BWindow(BRect(0, 0, 570, 410), B_TRANSLATE("MCP"), B_TITLED_WINDOW,
			B_AUTO_UPDATE_SIZE_LIMITS | B_QUIT_ON_WINDOW_CLOSE),
		fRunner(NULL)
	{
		fEnabled = new BCheckBox("enabled", B_TRANSLATE("Enable MCP"),
			new BMessage(kToggle));
		fUIAccess = new BCheckBox("ui access",
			B_TRANSLATE("Let agents see and use applications"),
			new BMessage(kToggleUI));
		fUIAccess->SetToolTip(B_TRANSLATE("Agents read the windows and "
			"controls of running applications and press, type and choose in "
			"them, without screenshots. Password fields are never read; "
			"controls that ask for confirmation wait for you."));
		fStatus = new BStringView("status", B_TRANSLATE("Connecting to MCP server…"));
		BTextView* description = new BTextView("description");
		description->SetText(B_TRANSLATE("Allow AI agents to use this computer through "
			"the Model Context Protocol. Connected agents can run commands and access "
			"files. Share the connection details only with agents you trust, on a "
			"trusted network. HTTP connections are not encrypted."));
		description->MakeEditable(false);
		description->MakeSelectable(false);
		description->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		description->SetExplicitMinSize(BSize(450, 65));
		fInfo = new BTextView("connection info");
		fInfo->MakeEditable(false);
		fInfo->SetFontAndColor(be_fixed_font);
		fInfo->SetInsets(8, 8, 8, 8);
		BScrollView* scroll = new BScrollView("connection scroll", fInfo, 0,
			false, true, B_FANCY_BORDER);
		scroll->SetExplicitMinSize(BSize(450, 225));
		fCopy = new BButton("copy", B_TRANSLATE("Copy connection info"),
			new BMessage(kCopy));
		fCopy->SetEnabled(false);
		BGroupView* desktop = new BGroupView(B_VERTICAL,
			B_USE_DEFAULT_SPACING);
		BLayoutBuilder::Group<>(desktop)
			.SetInsets(B_USE_WINDOW_INSETS)
			.Add(fEnabled)
			.Add(description)
			.Add(fUIAccess)
			.Add(fStatus)
			.Add(scroll)
			.AddGroup(B_HORIZONTAL)
				.AddGlue()
				.Add(fCopy)
			.End();
		BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
			.Add(desktop);
		CenterOnScreen();
		fMobile = new BMobileKit::Settings::ModelWindowPresentation(this);
		BMobileKit::PrepareWindow(this, [this](bool mobile) {
			SetMobileView(mobile);
		});
		BMessage refresh(kRefresh);
		fRunner = new BMessageRunner(BMessenger(this), &refresh, 3000000);
		PostMessage(kRefresh);
	}

	virtual ~MCPWindow()
	{
		delete fRunner;
		delete fMobile;
	}

	void SetMobileView(bool mobile)
	{
		fMobile->Set(mobile, [this]() {
			fMobileView = new BMobileKit::Settings::ModelNavigator(BMessage('mcpR'),
				[this](const BMessage&) -> BMobileKit::Settings::ModelPage* {
					return new MCPMobilePage(this);
				});
			// One page is the panel: no master and detail columns
			fMobileView->SetSplit(false);
			return fMobileView;
		});
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what == BMobileKit::B_MOBILE_VIEW_CHANGED) {
			SetMobileView(message->GetBool("mobile", false));
		} else if (message->what == kCopy) {
			if (fCopy->IsEnabled() && be_clipboard->Lock()) {
				be_clipboard->Clear();
				be_clipboard->Data()->AddData("text/plain", B_MIME_TYPE,
					fInfo->Text(), fInfo->TextLength());
				be_clipboard->Commit();
				be_clipboard->Unlock();
				if (fMobile->IsMobile()) {
					BMobileKit::ShowToast(this,
						B_TRANSLATE("Connection info copied"));
				}
			}
		} else if (message->what == kMobileToggle
			|| message->what == kMobileToggleUI) {
			// Flip the desktop check box and apply it the desktop's way
			BCheckBox* box = message->what == kMobileToggle
				? fEnabled : fUIAccess;
			if (!box->IsEnabled())
				return;
			box->SetValue(box->Value() == B_CONTROL_ON
				? B_CONTROL_OFF : B_CONTROL_ON);
			_Update(message->what == kMobileToggle ? kToggle : kToggleUI);
		} else if (message->what == kRefresh || message->what == kToggle
			|| message->what == kToggleUI)
			_Update(message->what);
		else
			BWindow::MessageReceived(message);
	}

private:
	void _Update(uint32 what)
	{
		bool toggle = what == kToggle;
		BMessage request(toggle ? kMCPSetEnabled : kMCPGetStatus);
		if (toggle)
			request.AddBool("enabled", fEnabled->Value() == B_CONTROL_ON);
		if (what == kToggleUI) {
			request.what = kMCPSetUIAccess;
			request.AddBool("ui_access", fUIAccess->Value() == B_CONTROL_ON);
		}
		BMessage reply;
		// The service quits while MCP is off and nobody asks; this starts it.
		status_t error = MCPServerSendRequest(request, reply, 1000000);
		bool available = error == B_OK;
		if (available)
			reply.FindInt32("error", &error);
		bool enabled = false, running = false;
		reply.FindBool("enabled", &enabled);
		reply.FindBool("running", &running);
		fEnabled->SetValue(enabled ? B_CONTROL_ON : B_CONTROL_OFF);
		fEnabled->SetEnabled(available);
		bool uiAccess = true;
		reply.FindBool("ui_access", &uiAccess);
		fUIAccess->SetValue(uiAccess ? B_CONTROL_ON : B_CONTROL_OFF);
		fUIAccess->SetEnabled(available);
		BString status;
		if (error != B_OK) {
			status.SetToFormat(B_TRANSLATE("MCP error: %s"), strerror(error));
		} else {
			status = running ? B_TRANSLATE("MCP is on. This setting is saved for future boots.")
				: B_TRANSLATE("MCP is off. No network connections are accepted.");
		}
		fStatus->SetText(status);
		const char* info = "";
		if (running)
			reply.FindString("connection_info", &info);
		if (strcmp(fInfo->Text(), info) != 0)
			fInfo->SetText(info);
		fCopy->SetEnabled(running && info[0] != '\0');
		if (fMobileView != NULL)
			fMobileView->Refresh();
	}

public:
	// What the mobile page shows
	bool IsEnabledOn() const { return fEnabled->Value() == B_CONTROL_ON; }
	bool IsAvailable() const { return fEnabled->IsEnabled(); }
	bool UIAccessOn() const { return fUIAccess->Value() == B_CONTROL_ON; }
	const char* Status() const { return fStatus->Text(); }
	const char* Info() const { return fInfo->Text(); }
	bool CanCopy() const { return fCopy->IsEnabled(); }

private:

	BCheckBox* fEnabled;
	BCheckBox* fUIAccess;
	BStringView* fStatus;
	BTextView* fInfo;
	BButton* fCopy;
	BMessageRunner* fRunner;
	BMobileKit::Settings::ModelWindowPresentation* fMobile;
	BMobileKit::Settings::ModelNavigator* fMobileView = NULL;
};


MCPMobilePage::MCPMobilePage(MCPWindow* window)
	:
	BMobileKit::Settings::ModelPage(B_TRANSLATE("MCP"), BMessage('mcpR')),
	fWindow(window)
{
	fTable = AddTable();
}


void
MCPMobilePage::Refresh()
{
	BMobileKit::Settings::TableRefill fill(fTable);
	fill.Switch(B_TRANSLATE("MCP"), fWindow->IsEnabledOn(),
		fWindow->IsAvailable() ? new BMessage(kMobileToggle) : NULL);
	fill.Note(B_TRANSLATE("Allow AI agents to use this computer through "
		"the Model Context Protocol. Connected agents can run commands and "
		"access files. Share the connection details only with agents you "
		"trust, on a trusted network. HTTP connections are not encrypted."));
	fill.Switch(B_TRANSLATE("Use applications"), fWindow->UIAccessOn(),
		fWindow->IsAvailable() ? new BMessage(kMobileToggleUI) : NULL);
	fill.Note(B_TRANSLATE("Agents read the windows and controls of running "
		"applications and press, type and choose in them, without "
		"screenshots. Password fields are never read; controls that ask for "
		"confirmation wait for you."));
	fill.Header(B_TRANSLATE("Status"));
	fill.Note(fWindow->Status());
	if (fWindow->CanCopy()) {
		fill.Header(B_TRANSLATE("Connection"));
		fill.Note(fWindow->Info(), false, be_fixed_font);
		fill.Row(B_TRANSLATE("Copy connection info"), NULL,
			new BMessage(kCopy))->SetGlyph(BMobileKit::B_GLYPH_ACTION);
	}
}


void
MCPMobilePage::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMobileToggle:
		case kMobileToggleUI:
		case kCopy:
			Window()->PostMessage(message);
			break;
		default:
			BMobileKit::Settings::ModelPage::MessageReceived(message);
	}
}


class MCPApplication : public BApplication {
public:
	MCPApplication() : BApplication("application/x-vnd.Haiku-MCP"), fWindow(NULL) {}
	virtual void ReadyToRun()
	{
		fWindow = new MCPWindow;
		fWindow->Show();
	}
	virtual void RefsReceived(BMessage*) { _Activate(); }
	virtual void ArgvReceived(int32, char**) { _Activate(); }

private:
	void _Activate()
	{
		if (fWindow != NULL && fWindow->Lock()) {
			fWindow->Activate();
			fWindow->Unlock();
		}
	}
	MCPWindow* fWindow;
};


int
main()
{
	MCPApplication app;
	app.Run();
	return 0;
}
