# Touch layouts of FileTypes, Tracker, VirtualMemory, Repositories, ScreenSaver, DataTranslations and Printers

These seven panels show an iPhone Settings-style layout under air/OS Mobile
(MobileShell, or a convertible folded for air/OS Mobile) and their usual
desktop window everywhere else. Each one declares `MOBV` in its rdef, calls
`BMobileKit::PrepareWindow()` and keeps its touch code in a `*Mobile.cpp`
file beside the window it changes. The desktop layout is not changed: on
entering the touch layout the desktop views are hidden, and on leaving it
they come back with the selection made on the touch side.

The layout comes from the private header
`headers/private/shared/MobilePrefsKit.h` (namespace
`BPrivate::MobilePrefs`; `UsePrivateHeaders shared`). Appearance, Power,
Screen and the other panels of the Preferences folder use the similar
`headers/private/preferences/MobilePreferences.h`; both draw with the Mobile
Kit's `MetalBar`, `TableView` and `ActionSheet`, so the panels look alike.

## The shared header

- `WindowPresentation` puts a touch root in place of the desktop views
  (`Enter`), frees the window's size limits while it is shown and puts
  everything back (`Leave`). `NeedsRebuild()` tells a window, from
  `FrameResized()`, that it crossed the phone/tablet width.
- A window narrower than 18 touch targets (810 pixels at 12 pt) is a phone:
  one column with drill-down and Back. Wider is a tablet: `BMobileKit::SplitView` puts
  the list (36 % of the width, at least seven targets) beside the page
  chosen in it.
- `SettingsPage` is a metal bar (Back named after the page it returns to,
  title, buttons) over a `TableView` or other content. `AddHeader`,
  `AddRow`, `AddSwitch` fill a table; `TableRefill` refills one and keeps
  its scroll position; `HighlightRow` marks the row on show on a tablet
  without sending its message.
- `ControlMirror` lists the check boxes, radio buttons, menu fields, list
  views and buttons of a desktop view as switches, check marks, value rows
  (an action sheet of the menu's items) and action rows that work those
  controls. The Tracker preferences use it.
- `ScrollPane`/`Scrolled()` scroll a view of any size (a translator's
  settings) without passing its minimum size up to the window.

The panels' rows work the desktop controls, or the same settings code, so
saving, Defaults and Revert stay where they were.

On a tablet, choosing a row replaces the detail page in the split view.
The master list stays attached and keeps its scroll position. Crossing
the phone/tablet threshold rebuilds the navigation for the new width.

## What each panel shows

| Panel | Phone | Tablet |
|---|---|---|
| VirtualMemory | One page: Enable switch, current swap, Automatic switch; manual volume (action sheet) and requested size (a page with the slider and sizes to tap); the reboot note, Defaults, Revert. | Same page (no list to split). |
| DataTranslations | Translators with icons → the translator's own settings view (scrolls if larger) with Info in the bar. | List beside the chosen translator's settings. |
| Tracker preferences | Settings pages → the page's controls as rows; Defaults and Revert rows on the list. | Pages beside the chosen page. |
| ScreenSaver | One table: Enable, start time, Turn off screen and its time, Password lock, lock time and password (system or a custom one set on its own page), screensaver choice, its settings with the preview, Test, screen corners (action sheets). Times are pages of check-marked times. | Table beside the chosen page (default: the screensaver list). |
| Printers | Printers (+ adds one) → driver, connection, comments, Make default, Print test page, print jobs (Restart / Cancel), Remove printer. The Add printer dialog is a page: Cancel, Add, name, printer type and connection (action sheets; ports in a second sheet). | List beside the chosen printer. |
| Repositories | Repositories with On/Off (+ adds one) → name, URL, Enabled switch (the task state while pkgman works), Remove repository. Adding is a page with the URL. | List beside the chosen repository or the add page. |
| FileTypes | Groups (supertypes), Application types → the group's types → the type: internal name and icon, type name and description (edited on a page), Open with (menu items plus Select and Same as, which open the file panel), extensions (tap to remove; add on a page), recognition rule (edited on a page), extra attributes, Remove file type. Application types: applications → name, signature, path, version, description, Launch, Show in Tracker, Edit. | Groups and types beside the chosen type (or the text being edited); applications beside the chosen one. |

The Tracker preferences window lives in Tracker, which has no touch layout
of its own and no `MOBV`. Like the file panel, it opts in by itself: it
calls `PrepareWindow()` with the file-panel flag and answers the shell's
`B_MOBILE_WINDOW_QUERY` with `"file panel"`. The Tracker preferences
launcher declares `MOBV` so that the shell lists it.

## Testing

Build the panels and `libtracker.so` in a Haiku tree, copy a panel to
`~/config/non-packaged/preferences/` in the test machine and start it, then
start MobileShell. For the Tracker preferences copy `libtracker.so` to
`~/config/non-packaged/lib/`, quit Tracker and start it with
`LIBRARY_PATH=/boot/home/config/non-packaged/lib:/boot/system/lib`, then
open the Tracker preference. Try `screenmode 720 1280` (phone) and
`screenmode 1280 800` (tablet), and quit MobileShell with a page open: the
desktop window has to come back as it was, with the item chosen on the touch
side selected.

## Print and page setup

Under MobileShell, print and page setup place the printer selector, paper
settings and page range in a scrollable column. The dialog buttons stay in
view. The Preview driver and drivers using the shared print library use
this layout for their own paper and job settings. The panels return the
same printer settings to the calling application as on the desktop.

## Not done

- Windows these panels open from other teams or from the desktop code keep
  their desktop layout, including
  FileTypes' New file type, attribute and application type editors and the
  Remove uninstalled progress window.
- Settings views made by add-ons (translators, screensavers) keep their own
  desktop-sized controls; they are shown in a scrolling page.
- Colour controls, sliders and text fields of the Tracker settings views are
  not mirrored (the used/free/warning space colours of Volume icons, for
  example); the rows cover the check boxes, radio buttons, menus and buttons.
- The FileTypes icon editor is desktop only.
