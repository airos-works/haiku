# Connecting an app to MobileShell

## 1. The header

- `#include <MobileKit.h>`. It is header-only and needs no extra library
  beyond `libbe`, plus `tracker` for `ImagePicker`.
- Apps built against an older SDK vendor a copy and include it by path.
  `B_MOBILE_KIT_VERSION` tells which version a copy provides.
- To refresh a vendored copy:
  1. Copy the **whole** canonical file, and update the copy's recorded
     revision and license notes.
  2. Check package revisions and any attribution hash.
  3. Run `tools/mobile-kit/check-vendored.sh APP` in the Haiku tree. It
     lists the copies and checks that every kit string is in the catalog.
- Keep app extensions in the app's own files, never in the copy.
- Kit names must not clash with private headers that the same translation
  unit includes. Build everything that includes the kit, which for in-tree
  work means all of `haiku.hpkg` (preferences and Tracker include it).

## 2. Declare support

```rdef
resource(1, "Mobile Kit") #'MOBV' $"01";
```

- Put this in the app's compiled resource definition, beside the
  `app_signature`. The byte is the launcher protocol version: keep it at 01.
- A resource that sits only in a source file doesn't count until it is
  compiled into the executable (`rc` + `xres`). Verify on the target with
  `BMobileKit::SupportsMobileView(ref)`.
- The launcher lists only apps in the applications and preferences
  directories. Desktop-only apps get a labelled, closable card in the task
  switcher and are minimized when the shell takes over.

## 3. Prepare each primary window

Build the desktop layout exactly as usual. At the end of the constructor,
after the controls and the model exist and **before the first `Show()`**,
call:

```cpp
using namespace BMobileKit;
fMode.reset(new TouchPresentation(this, desktopRoot, touchRoot));
PrepareWindow(this, [this](bool mobile) { (*fMode)(mobile); });
WatchIdiom(this);
```

- `PrepareWindow` installs filters on the window: the shell query,
  gesture Back and hold routing. It asks a running shell for the work
  area. If there is one, it calls `change(true)` on the window's thread,
  removes the border and fits the window. Without a shell, it just
  returns.
- `TouchPresentation` swaps the two roots and saves the desktop frame and
  size limits, then restores them on the way back.
  - A custom switch (a `BCardLayout` holding two toolbars over one shared
    document view, for example) is fine too. It must be idempotent and must
    restore the frame and limits.
  - The detached root is not owned by the window: delete it in the window's
    destructor, as in `assets/ReaderWindow.cpp`.
- Prepare dialogs only when they should take the touch layout. A prepared
  dialog that is already open when the shell starts is adopted then. Other
  dialogs, modal or subset windows, keep their desktop form, centered.
- A full-screen window with `B_FLOATING_ALL_WINDOW_FEEL` (a movie player)
  answers `B_MOBILE_WINDOW_QUERY` with `"primary"` = true, and uses the
  normal feel while mobile so the home screen can minimize it.
- System file, print and page-setup panels adapt by themselves: keep using
  `BFilePanel` with the same filters and messages.

## 4. Handle the change messages on the window looper

```cpp
case BMobileKit::B_MOBILE_VIEW_CHANGED:
	(*fMode)(message->GetBool("mobile", false));
	return;
case BMobileKit::B_MOBILE_IDIOM_CHANGED:
	_LayoutForIdiom(BMobileKit::WindowIdiom(this));	// phone stack or tablet split
	return;
case BMobileKit::B_MOBILE_ORIENTATION_CHANGED:
	...
```

- The same mode can arrive more than once, for example after the shell
  recovers from a crash. Make the switch a no-op when nothing changed.
- When leaving the touch layout:
  - Dismiss transient UI (action sheets, popovers, bottom sheets) through
    the `BMessenger`s you kept.
  - Restore the desktop frame (clamped to the screen), the size limits, the
    flags and the default button.
  - Check that the window can shrink again.
- Keep the desktop geometry. Preferences saved while mobile must store the
  *desktop* frame, not the full-screen one.
- Let the shell update the frame when the keyboard opens or the work area
  changes. Set size limits and layout maxima so the main view can fill that
  area: no fixed maximum sizes in the touch root.

## 5. Keep one model

- Every touch control sends the **same command messages** as the desktop
  controls, to the same handler. Where a control needs a custom target, set
  it after attachment (`AttachedToWindow`), or with `FormView::SetTarget`,
  `SetTarget(BMessenger)` and similar.
- Mirror state both ways. When a value changes, update the desktop control
  and the touch control from the model (`SetValue` on both, without
  re-invoking).
- Preserve the selected record, scroll position, draft text, playback and
  navigation stack through presentation, idiom, rotation and keyboard
  changes. Key everything by stable ID.
- Keep blocking I/O off the looper. Discard stale replies by record ID and
  request generation.
- Undo: snapshot the identities before offering Undo, and reject expired
  undo events. A change that arrives during the Undo interval belongs to
  the new model.

## 6. Touch specifics

- Text: set `KeyboardTraits` per field. When `B_MOBILE_KEYBOARD_CHANGED`
  arrives or the frame shrinks, scroll the focused field into view
  (`ScrollView::ScrollToRect`).
- Scrolling: wrap lists and documents in `Scroll()` (it keeps the
  `BScrollView` API and shows temporary indicators while mobile) or
  `ScrollView` (kinetic, pull to refresh, zoom).
  - Never use two scroll owners on one axis.
  - Under the shell, finger drags arrive as pixel wheel events
    (`be:wheel_pixel_delta_*`, `be:wheel_phase`). Custom views that should
    scroll must handle those.
- Canvases: `SetDirectTouch(view, true)` with the window locked and the view
  attached. Fingers elsewhere still scroll and select. Turn it off before
  removing the view, and while a pan tool is active.
- Back: prepared windows get `B_MOBILE_NAVIGATE_BACK`, and the kit invokes
  the visible Back button. Make sure your Back action pops the same stack
  that Escape pops.
- Page ownership: `NavigationController` (and `NavigationView`) own the
  pages pushed onto them and **delete a page when it is popped** (`Back`,
  `PopTo`, `PopToRoot`, `SetPages`). Build a fresh page for each push, or
  keep the content in a view you re-parent. Never keep a pointer to a page
  that can be popped.

## 7. Preferences panels

Put the touch code in a `*Mobile.cpp` beside the window it changes. Build
pages with `BMobileKit::Settings` (`FormPage`, `ListPage`, `Navigator`,
`WindowPresentation`, `ControlMirror`, `TableRefill`). The rows operate the
panel's desktop controls or settings code, so Apply, Revert and Defaults
stay in one place. Rebuild the pages after each change. Crossing the
phone/tablet width rebuilds the navigation (`NeedsRebuild()` from
`FrameResized`).

## Traps found in this fork

- **app_server drops clicks on a window that has a modal subset window.** A
  modal popover or panel can never be tapped outside. The kit's `Popover`
  and `ActionSheet` panels are floating-subset for this reason: don't make
  your own transient panels modal.
- **A view with its own layout** is added to its parent as that `BLayout`, so
  overriding the view's `MinSize()` or `PreferredSize()` does nothing.
  Subclass the layout instead (`BaseMinSize`…).
- The Haiku layouter gives a **weight-0 item only its minimum width**.
- `B_AUTO_UPDATE_SIZE_LIMITS` plus a `BStringView` can cap the window width
  at the label's text, and the desktop window then won't grow back after a
  touch session. See the airos-native-ui layout traps.
- Headers copied before December 2026 lack the window filter that lets the
  shell adopt an already-open prepared dialog. Refresh old copies.
- On the X12 the tablet server restarts MobileShell at most three times,
  then reports that it "keeps quitting". When testing a modified shell,
  point the signature's app hint at it, and put it back afterwards.
- Attaching the X12's keyboard folio quits the shell (laptop mode).
- `BControl` keeps an empty label as `NULL`, so `Label()` on a `MetalButton`
  made with `""` is `NULL`: never `strcmp` it unchecked (Tracker crashed in
  `PrepareWindow` that way).
- `view->IsHidden()` with no argument is also true while the *window* is
  hidden, and a window being prepared often is. To save and restore which
  desktop views you hid, ask `view->IsHidden(view)`.
- `PrepareWindow` calls `change(true)` synchronously, so the touch layout is
  built inside the constructor or `Init()`: everything it touches must
  exist by then.
- When a large desktop window adopts touch (Tracker, Terminal), hide its bars
  and panes rather than removing them, and lock what a finger could still
  drag. A collapsed `BSplitView` pane keeps a splitter at the window's edge,
  and an edge swipe pulls it open (`PaneSplitView::SetLocked`).
