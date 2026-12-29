/*
 * Distributed under the terms of the MIT License.
 */
#ifndef _UI_THEME_H
#define _UI_THEME_H

#include <SupportDefs.h>


namespace BPrivate {

// Stored with each appearance's colors. Keep these values stable.
enum {
	kDefaultTheme = 0,
	kBubblegumTheme = 1,
	kArcadeTheme = 2,
	kFolioTheme = 3,
	kHarbourTheme = 4,
	kThemeCount
};

// Optional uint8 field in a set_ui_colors() message. Individual color
// changes leave the style of the controls and window frames alone.
static const char* const kThemeField = "be:ui_theme";

uint8 ui_theme();

} // namespace BPrivate

#endif
