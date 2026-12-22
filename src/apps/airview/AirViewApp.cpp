/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "AirViewApp.h"

#include <dlfcn.h>
#include <stdio.h>

#include <AboutWindow.h>
#include <Catalog.h>
#include <Entry.h>
#include <FilePanel.h>
#include <Path.h>
#include <Screen.h>

#include "AirViewWindow.h"
#include "Constants.h"
#include "ImageLoader.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "AirViewApp"


// The one that ShowImage had, whose place airView takes: file types, settings
// and scripts that refer to it keep working.
const char* kApplicationSignature = "application/x-vnd.Haiku-ShowImage";


AirViewApp::AirViewApp()
	:
	BApplication(kApplicationSignature),
	fOpenPanel(NULL),
	fPanelOpen(false),
	fWindowCount(0)
{
}


AirViewApp::~AirViewApp()
{
	delete fOpenPanel;
}


/*static*/ bool
AirViewApp::IsDesktopComposited()
{
	// The function comes with app_server's compositor; systems without it
	// have no windows to see through.
	typedef bool (*composited_function)();
	static composited_function sFunction = (composited_function)dlsym(
		RTLD_DEFAULT, "is_composited_desktop");
	return sFunction != NULL && sFunction();
}


void
AirViewApp::ArgvReceived(int32 argc, char** argv)
{
	const char* directory = NULL;
	if (CurrentMessage() != NULL)
		CurrentMessage()->FindString("cwd", &directory);

	BMessage refs(B_REFS_RECEIVED);
	for (int32 i = 1; i < argc; i++) {
		BPath path;
		if (argv[i][0] == '/' || directory == NULL)
			path.SetTo(argv[i]);
		else
			path.SetTo(directory, argv[i]);
		entry_ref ref;
		BEntry entry(path.Path());
		if (entry.Exists() && entry.GetRef(&ref) == B_OK)
			refs.AddRef("refs", &ref);
		else
			fprintf(stderr, "airView: no such file: %s\n", argv[i]);
	}
	if (refs.HasRef("refs"))
		RefsReceived(&refs);
}


void
AirViewApp::ReadyToRun()
{
	if (fWindowCount == 0)
		_ShowOpenPanel();
}


void
AirViewApp::RefsReceived(BMessage* message)
{
	fPanelOpen = false;

	// Tracker tells which window the files come from, to go on from there
	BMessenger tracker;
	message->FindMessenger("TrackerViewToken", &tracker);

	entry_ref ref;
	for (int32 i = 0; message->FindRef("refs", i, &ref) == B_OK; i++) {
		BRect frame(60, 60, 60 + 799, 60 + 599);
		if (fSettings.Lock()) {
			frame = fSettings.GetRect("WindowFrame", frame);
			fSettings.Unlock();
		}
		frame.OffsetBy(20 * (fWindowCount % 10), 20 * (fWindowCount % 10));
		BRect screen = BScreen().Frame();
		if (frame.Width() > screen.Width() - 40)
			frame.right = frame.left + screen.Width() - 40;
		if (frame.Height() > screen.Height() - 60)
			frame.bottom = frame.top + screen.Height() - 60;
		if (!screen.Contains(frame)) {
			frame.OffsetTo(screen.left + 20 + 20 * (fWindowCount % 5),
				screen.top + 40 + 20 * (fWindowCount % 5));
		}
		fWindowCount++;
		(new AirViewWindow(frame, ref, tracker))->Run();
			// it shows itself once it knows the size of the image
	}
}


void
AirViewApp::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgOpen:
			_ShowOpenPanel();
			break;

		case B_CANCEL:
			fPanelOpen = false;
			_QuitWhenDone();
			break;

		case kMsgWindowClosed:
			fWindowCount--;
			_QuitWhenDone();
			break;

		default:
			BApplication::MessageReceived(message);
	}
}


void
AirViewApp::_ShowOpenPanel()
{
	if (fOpenPanel == NULL) {
		fOpenPanel = new BFilePanel(B_OPEN_PANEL);
		fOpenPanel->Window()->SetTitle(B_TRANSLATE("Open images"));
	}
	fPanelOpen = true;
	fOpenPanel->Show();
}


void
AirViewApp::_QuitWhenDone()
{
	if (fWindowCount <= 0 && !fPanelOpen)
		PostMessage(B_QUIT_REQUESTED);
}


bool
AirViewApp::QuitRequested()
{
	// the windows ask about changes themselves
	if (!BApplication::QuitRequested())
		return false;
	ImageLoader::Default().Stop();
	return true;
}


void
AirViewApp::AboutRequested()
{
	BAboutWindow* about = new BAboutWindow(B_TRANSLATE_SYSTEM_NAME("airView"),
		kApplicationSignature);
	about->AddDescription(B_TRANSLATE("Shows images and photos, and edits "
		"them."));
	about->AddCopyright(2026, "air/OS");
	const char* const credits[] = {
		"ShowImage: Fernando Francisco de Oliveira, Michael Wilber, "
			"Michael Pfeiffer, Ryan Leavengood, Stephan Aßmus, "
			"Axel Dörfler, Haiku, Inc.",
		"Material Design Icons: Pictogrammers (Apache License 2.0)",
		NULL
	};
	about->AddAuthors((const char**)credits);
	about->Show();
}


int
main()
{
	AirViewApp app;
	app.Run();
	return 0;
}
