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
};
