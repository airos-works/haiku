/*
 * A small text-document app that follows the air/OS desktop conventions:
 * standard menus and shortcuts, layout-built window, async "Save changes?"
 * (shown as a sheet on air/OS), file panels as sheets, restored and clamped
 * window frame, live colour changes and localized strings.
 *
 * Build (air/OS SDK):
 *   . /data1/airos/sdk/x86_64/env.sh
 *   ${CROSS}g++ --sysroot=$SYSROOT -specs=$UNWIND_SPECS -std=c++17 -Wall \
 *       -I$SYSROOT/boot/system/develop/headers/private/interface \
 *       DocumentWindow.cpp -o Notes -lbe -ltracker -llocalestub
 *   $TOOLS/rc/rc -o Notes.rsrc Notes.rdef && $TOOLS/xres -o Notes Notes.rsrc
 *
 * Notes.rdef needs at least:
 *   resource app_signature "application/x-vnd.example-Notes";
 *   resource app_flags B_MULTIPLE_LAUNCH;
 *   resource app_version { major = 1, middle = 0, minor = 0,
 *       variety = B_APPV_FINAL, internal = 0,
 *       short_info = "Notes", long_info = "Notes for air/OS" };
 *   resource vector_icon { ... };	// from Icon-O-Matic
 *
 * Distributed under the terms of the MIT License.
 */

#include <AboutWindow.h>
#include <Alert.h>
#include <Application.h>
#include <Catalog.h>
#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <FilePanel.h>
#include <FindDirectory.h>
#include <LayoutBuilder.h>
#include <MenuBar.h>
#include <MenuItem.h>
#include <Path.h>
#include <RecentItems.h>
#include <Screen.h>
#include <ScrollView.h>
#include <String.h>
#include <StringView.h>
#include <TextView.h>
#include <Window.h>

#include <stdio.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "NotesWindow"


static const char* kSignature = "application/x-vnd.example-Notes";

enum {
	kMsgNew = 'new_',
	kMsgOpen = 'open',
	kMsgSave = 'save',
	kMsgSaveAs = 'svas',
	kMsgSettings = 'sett',
	kMsgSaveReply = 'svrp',
	kMsgTextChanged = 'txch'
};


// A text view that reports edits, so the window can track "modified".
class NoteTextView : public BTextView {
public:
	NoteTextView()
		:
		BTextView("text", B_WILL_DRAW | B_FRAME_EVENTS | B_NAVIGABLE)
	{
		SetDoesUndo(true);
		SetStylable(false);
	}

protected:
	virtual void InsertText(const char* text, int32 length, int32 offset,
		const text_run_array* runs)
	{
		BTextView::InsertText(text, length, offset, runs);
		_Changed();
	}

	virtual void DeleteText(int32 from, int32 to)
	{
		BTextView::DeleteText(from, to);
		_Changed();
	}

private:
	void _Changed()
	{
		if (Window() != NULL)
			Window()->PostMessage(kMsgTextChanged);
	}
};


class NotesWindow : public BWindow {
public:
	NotesWindow(BRect frame, const entry_ref* ref)
		:
		BWindow(frame, B_TRANSLATE("Untitled"), B_DOCUMENT_WINDOW,
			B_ASYNCHRONOUS_CONTROLS | B_AUTO_UPDATE_SIZE_LIMITS),
		fSavePanel(NULL),
		fModified(false),
		fQuitAfterSave(false),
		fDiscard(false)
	{
		fText = new NoteTextView();
		fScroll = new BScrollView("scroll", fText, B_WILL_DRAW, false, true,
			B_NO_BORDER);

		fStatus = new BStringView("status", "");
		// A status label must not cap the window width at its text.
		fStatus->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));

		BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
			.Add(_BuildMenuBar())
			.Add(fScroll, 1.0f)
			.AddGroup(B_HORIZONTAL)
				.SetInsets(B_USE_HALF_ITEM_INSETS)
				.Add(fStatus)
			.End();

		if (ref != NULL)
			_Load(*ref);
		_UpdateTitle();
		fText->MakeFocus(true);
		sWindowCount++;
	}

	virtual ~NotesWindow()
	{
		delete fSavePanel;
		// Closing the last document window quits the application.
		if (--sWindowCount == 0)
			be_app->PostMessage(B_QUIT_REQUESTED);
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgTextChanged:
				if (!fModified) {
					fModified = true;
					_UpdateTitle();
				}
				break;

			case kMsgSave:
				if (fRef.name == NULL)
					_ShowSavePanel();
				else
					_Save(fRef);
				break;

			case kMsgSaveAs:
				_ShowSavePanel();
				break;

			case B_SAVE_REQUESTED:
			{
				entry_ref dir;
				const char* name;
				if (message->FindRef("directory", &dir) == B_OK
					&& message->FindString("name", &name) == B_OK) {
					BDirectory directory(&dir);
					BEntry entry(&directory, name);
					entry_ref ref;
					if (entry.GetRef(&ref) == B_OK)
						_Save(ref);
				}
				break;
			}

			case kMsgSaveReply:
			{
				// Buttons: 0 "Don't save", 1 "Cancel", 2 "Save" (default).
				int32 which = message->GetInt32("which", 1);
				if (which == 0) {
					fDiscard = true;
					PostMessage(B_QUIT_REQUESTED);
				} else if (which == 2) {
					fQuitAfterSave = true;
					PostMessage(kMsgSave);
				}
				break;
			}

			case B_COLORS_UPDATED:
				// Views using SetViewUIColor()/SetHighUIColor() follow by
				// themselves; recompute anything cached here.
				BWindow::MessageReceived(message);
				break;

			default:
				BWindow::MessageReceived(message);
		}
	}

	virtual void MenusBeginning()
	{
		fSaveItem->SetEnabled(fModified || fRef.name == NULL);
	}

	virtual bool QuitRequested()
	{
		if (!fModified || fDiscard) {
			_SaveFrame();
			return true;
		}
		BString text(B_TRANSLATE("Save changes to \"%name%\" before "
			"closing?"));
		text.ReplaceFirst("%name%", Title());
		BAlert* alert = new BAlert(Title(), text.String(),
			B_TRANSLATE("Don't save"), B_TRANSLATE("Cancel"),
			B_TRANSLATE("Save"), B_WIDTH_AS_USUAL, B_OFFSET_SPACING,
			B_WARNING_ALERT);
		alert->SetShortcut(1, B_ESCAPE);
		// Asynchronous: the window keeps drawing; on air/OS the alert is a
		// sheet of this window.
		alert->Go(new BInvoker(new BMessage(kMsgSaveReply), this));
		return false;
	}

private:
	BMenuBar* _BuildMenuBar()
	{
		BMenuBar* bar = new BMenuBar("menu bar");
		BMenu* recent = BRecentFilesList::NewFileListMenu(
			B_TRANSLATE("Open recent"), NULL, NULL, be_app, 10, false, NULL,
			kSignature);
		BMenuItem* recentItem = new BMenuItem(recent);

		BLayoutBuilder::Menu<>(bar)
			.AddMenu(B_TRANSLATE("File"))
				.AddItem(B_TRANSLATE("New"), kMsgNew, 'N')
				.AddItem(B_TRANSLATE("Open" B_UTF8_ELLIPSIS), kMsgOpen, 'O')
				.AddItem(recentItem)
				.AddSeparator()
				.AddItem(B_TRANSLATE("Close"), B_QUIT_REQUESTED, 'W')
				.AddItem(B_TRANSLATE("Save"), kMsgSave, 'S')
					.GetItem(fSaveItem)
				.AddItem(B_TRANSLATE("Save as" B_UTF8_ELLIPSIS), kMsgSaveAs,
					'S', B_SHIFT_KEY)
				.AddSeparator()
				.AddItem(B_TRANSLATE("Settings" B_UTF8_ELLIPSIS),
					kMsgSettings, ',')
				.AddItem(B_TRANSLATE("About Notes"), B_ABOUT_REQUESTED)
				.AddSeparator()
				.AddItem(B_TRANSLATE("Quit"), B_QUIT_REQUESTED, 'Q')
			.End()
			.AddMenu(B_TRANSLATE("Edit"))
				.AddItem(B_TRANSLATE("Undo"), B_UNDO, 'Z')
				.AddItem(B_TRANSLATE("Redo"), B_REDO, 'Z', B_SHIFT_KEY)
				.AddSeparator()
				.AddItem(B_TRANSLATE("Cut"), B_CUT, 'X')
				.AddItem(B_TRANSLATE("Copy"), B_COPY, 'C')
				.AddItem(B_TRANSLATE("Paste"), B_PASTE, 'V')
				.AddSeparator()
				.AddItem(B_TRANSLATE("Select all"), B_SELECT_ALL, 'A')
			.End();

		// App-level commands go to the application; edit commands to the
		// focus view; the rest to this window (the default target).
		bar->ItemAt(0)->Submenu()->FindItem(kMsgNew)->SetTarget(be_app);
		bar->ItemAt(0)->Submenu()->FindItem(kMsgOpen)->SetTarget(be_app);
		bar->ItemAt(0)->Submenu()->FindItem(B_ABOUT_REQUESTED)
			->SetTarget(be_app);
		BMenuItem* quit = bar->ItemAt(0)->Submenu()->FindItem(
			B_TRANSLATE("Quit"));
		quit->SetTarget(be_app);
		for (int32 i = 0; BMenuItem* item = bar->ItemAt(1)->Submenu()
				->ItemAt(i); i++) {
			if (item->Message() != NULL)
				item->SetTarget(NULL, this);	// NULL handler: focus view
		}
		return bar;
	}

	void _ShowSavePanel()
	{
		if (fSavePanel == NULL) {
			BMessenger target(this);
			fSavePanel = new BFilePanel(B_SAVE_PANEL, &target);
		}
		fSavePanel->SetSaveText(fRef.name != NULL ? fRef.name
			: B_TRANSLATE("Untitled"));
		fSavePanel->Show();	// a sheet of this window on air/OS
	}

	void _Load(const entry_ref& ref)
	{
		BFile file(&ref, B_READ_ONLY);
		off_t size;
		if (file.InitCheck() != B_OK || file.GetSize(&size) != B_OK) {
			_SetStatus(B_TRANSLATE("Couldn't open the file."));
			return;
		}
		BString text;
		char* buffer = text.LockBuffer(size + 1);
		ssize_t bytes = file.Read(buffer, size);
		text.UnlockBuffer(bytes > 0 ? bytes : 0);
		fText->SetText(text.String());
		fRef = ref;
		fModified = false;
	}

	void _Save(const entry_ref& ref)
	{
		BFile file(&ref, B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
		if (file.InitCheck() != B_OK
			|| file.Write(fText->Text(), fText->TextLength())
				!= fText->TextLength()) {
			BString text(B_TRANSLATE("Couldn't save \"%name%\". Check that "
				"the disk has space and that you can write to the folder."));
			text.ReplaceFirst("%name%", ref.name);
			(new BAlert(B_TRANSLATE("Save"), text.String(), B_TRANSLATE("OK"),
				NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT))->Go(NULL);
			fQuitAfterSave = false;
			return;
		}
		fRef = ref;
		fModified = false;
		_UpdateTitle();
		_SetStatus(B_TRANSLATE("Saved"));
		if (fQuitAfterSave)
			PostMessage(B_QUIT_REQUESTED);
	}

	void _UpdateTitle()
	{
		SetTitle(fRef.name != NULL ? fRef.name : B_TRANSLATE("Untitled"));
	}

	void _SetStatus(const char* text)
	{
		fStatus->SetText(text);
	}

	void _SaveFrame()
	{
		BMessage settings;
		settings.AddRect("frame", Frame());
		BPath path;
		if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK
			|| path.Append("Notes_settings") != B_OK)
			return;
		BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
		if (file.InitCheck() == B_OK)
			settings.Flatten(&file);
	}

private:
	NoteTextView*	fText;
	BScrollView*	fScroll;
	BStringView*	fStatus;
	BMenuItem*		fSaveItem;
	BFilePanel*		fSavePanel;
	entry_ref		fRef;
	bool			fModified;
	bool			fQuitAfterSave;
	bool			fDiscard;

	static int32	sWindowCount;
};


int32 NotesWindow::sWindowCount = 0;


class NotesApp : public BApplication {
public:
	NotesApp()
		:
		BApplication(kSignature),
		fOpenPanel(NULL),
		fOpened(false)
	{
	}

	virtual ~NotesApp()
	{
		delete fOpenPanel;
	}

	virtual void ReadyToRun()
	{
		if (!fOpened)
			_NewWindow(NULL);
	}

	virtual void RefsReceived(BMessage* message)
	{
		entry_ref ref;
		for (int32 i = 0; message->FindRef("refs", i, &ref) == B_OK; i++)
			_NewWindow(&ref);
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgNew:
				_NewWindow(NULL);
				break;
			case kMsgOpen:
				if (fOpenPanel == NULL)
					fOpenPanel = new BFilePanel(B_OPEN_PANEL);
				fOpenPanel->Show();
				break;
			default:
				BApplication::MessageReceived(message);
		}
	}

	virtual void AboutRequested()
	{
		BAboutWindow* about = new BAboutWindow(
			B_TRANSLATE_SYSTEM_NAME("Notes"), kSignature);
		about->AddDescription(B_TRANSLATE("Plain text notes for air/OS."));
		about->AddCopyright(2026, "Example authors");
		about->Show();
	}

private:
	void _NewWindow(const entry_ref* ref)
	{
		fOpened = true;
		BRect frame(0, 0, 560, 420);
		frame.OffsetTo(100, 100);

		// Restore the last frame, clamped to the current screen; cascade
		// later windows by the tab height.
		BPath path;
		BFile file;
		BMessage settings;
		if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) == B_OK
			&& path.Append("Notes_settings") == B_OK
			&& file.SetTo(path.Path(), B_READ_ONLY) == B_OK
			&& settings.Unflatten(&file) == B_OK)
			settings.FindRect("frame", &frame);
		frame.OffsetBy(CountWindows() * 24, CountWindows() * 24);
		BRect screen = BScreen().Frame().InsetByCopy(8, 8);
		if (frame.Width() > screen.Width())
			frame.right = frame.left + screen.Width();
		if (frame.Height() > screen.Height())
			frame.bottom = frame.top + screen.Height();
		if (!screen.Contains(frame))
			frame.OffsetTo(screen.LeftTop() + BPoint(24, 24));

		NotesWindow* window = new NotesWindow(frame, ref);
		window->Show();
	}

	BFilePanel*	fOpenPanel;
	bool		fOpened;
};


int
main()
{
	NotesApp app;
	app.Run();
	return 0;
}
