/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */


/*!	The strings Mobile Kit (headers/os/MobileKit.h) draws itself, marked
	for libbe's catalog: the kit is all inline, so the applications that use
	it are where the strings are compiled, and the catalog extraction would
	not see them there. The kit looks them up in libbe's catalog, context
	"MobileKit" (BMobileKit::Detail::KitString()).

	Keep this list in step with the kit's KitString() calls; the kit's
	check (tools/mobile_kit/check-vendored.sh) compares them.
*/


#include <Catalog.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "MobileKit"


// never used: only for the catalog extraction
__attribute__((unused)) static const char* const kMobileKitStrings[] = {
	// buttons
	B_TRANSLATE_MARK("Back"),
	B_TRANSLATE_MARK("Lower limit"),
	B_TRANSLATE_MARK("Upper limit"),
	B_TRANSLATE_MARK("Cancel"),
	B_TRANSLATE_MARK("Delete"),
	B_TRANSLATE_MARK("More"),
	B_TRANSLATE_MARK("OK"),
	// switches
	B_TRANSLATE_MARK("ON"),
	B_TRANSLATE_MARK("OFF"),
	B_TRANSLATE_MARK("On"),
	B_TRANSLATE_MARK("Off"),
	// pickers and calendars
	B_TRANSLATE_MARK("AM"),
	B_TRANSLATE_MARK("PM"),
	B_TRANSLATE_MARK("Today"),
	B_TRANSLATE_MARK("%d hours"),
	B_TRANSLATE_MARK("%d min"),
	// pull to refresh
	B_TRANSLATE_MARK("Pull down to refresh"),
	B_TRANSLATE_MARK("Release to refresh"),
	B_TRANSLATE_MARK("Updating…"),
	// alerts
	B_TRANSLATE_MARK("Name"),
	B_TRANSLATE_MARK("Password"),
	// share sheet and image picker
	B_TRANSLATE_MARK("Copy"),
	B_TRANSLATE_MARK("Mail"),
	B_TRANSLATE_MARK("Open in %s"),
	B_TRANSLATE_MARK("Show in Files"),
	B_TRANSLATE_MARK("Choose a picture"),
	// accessibility
	B_TRANSLATE_MARK("Page %d of %d"),
	B_TRANSLATE_MARK("In progress"),
	// accessibility labels for glyphs and close buttons
	B_TRANSLATE_MARK("Add"),
	B_TRANSLATE_MARK("Attach"),
	B_TRANSLATE_MARK("Bookmarks"),
	B_TRANSLATE_MARK("Brush"),
	B_TRANSLATE_MARK("Calendar"),
	B_TRANSLATE_MARK("Camera"),
	B_TRANSLATE_MARK("Check"),
	B_TRANSLATE_MARK("Clear"),
	B_TRANSLATE_MARK("Close"),
	B_TRANSLATE_MARK("Close %s"),
	B_TRANSLATE_MARK("Compose"),
	B_TRANSLATE_MARK("Contacts"),
	B_TRANSLATE_MARK("Down"),
	B_TRANSLATE_MARK("Download"),
	B_TRANSLATE_MARK("Edit"),
	B_TRANSLATE_MARK("Fast forward"),
	B_TRANSLATE_MARK("Filter"),
	B_TRANSLATE_MARK("Flag"),
	B_TRANSLATE_MARK("Folder"),
	B_TRANSLATE_MARK("Forward"),
	B_TRANSLATE_MARK("Globe"),
	B_TRANSLATE_MARK("Grid"),
	B_TRANSLATE_MARK("Heart"),
	B_TRANSLATE_MARK("History"),
	B_TRANSLATE_MARK("Home"),
	B_TRANSLATE_MARK("Info"),
	B_TRANSLATE_MARK("Keyboard"),
	B_TRANSLATE_MARK("Layers"),
	B_TRANSLATE_MARK("List"),
	B_TRANSLATE_MARK("Location"),
	B_TRANSLATE_MARK("Lock"),
	B_TRANSLATE_MARK("Microphone"),
	B_TRANSLATE_MARK("Music"),
	B_TRANSLATE_MARK("Next"),
	B_TRANSLATE_MARK("Organize"),
	B_TRANSLATE_MARK("Pages"),
	B_TRANSLATE_MARK("Pause"),
	B_TRANSLATE_MARK("Picture"),
	B_TRANSLATE_MARK("Play"),
	B_TRANSLATE_MARK("Playback position"),
	B_TRANSLATE_MARK("Preview"),
	B_TRANSLATE_MARK("Previous"),
	B_TRANSLATE_MARK("Print"),
	B_TRANSLATE_MARK("Private browsing"),
	B_TRANSLATE_MARK("Reading list"),
	B_TRANSLATE_MARK("Redo"),
	B_TRANSLATE_MARK("Reload"),
	B_TRANSLATE_MARK("Remove"),
	B_TRANSLATE_MARK("Repeat"),
	B_TRANSLATE_MARK("Repeat one"),
	B_TRANSLATE_MARK("Reply"),
	B_TRANSLATE_MARK("Rewind"),
	B_TRANSLATE_MARK("Search"),
	B_TRANSLATE_MARK("Settings"),
	B_TRANSLATE_MARK("Share"),
	B_TRANSLATE_MARK("Show details"),
	B_TRANSLATE_MARK("Show delete button"),
	B_TRANSLATE_MARK("Shuffle"),
	B_TRANSLATE_MARK("Sort"),
	B_TRANSLATE_MARK("Star"),
	B_TRANSLATE_MARK("Stop"),
	B_TRANSLATE_MARK("Trash"),
	B_TRANSLATE_MARK("Undo"),
	B_TRANSLATE_MARK("Up"),
	B_TRANSLATE_MARK("Volume"),
	B_TRANSLATE_MARK("Volume up"),
	B_TRANSLATE_MARK("Warning"),
	B_TRANSLATE_MARK("Wi-Fi"),
	B_TRANSLATE_MARK("Zoom in"),
	B_TRANSLATE_MARK("Zoom out"),
};
