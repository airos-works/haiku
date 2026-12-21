# Windows, menus and dialogs

## Window types

| Window | Constructor type, or look + feel | Use |
| --- | --- | --- |
| Main or utility window | `B_TITLED_WINDOW` | Most apps and utilities |
| Document | `B_DOCUMENT_WINDOW` (resize knob on the scroll bar corner) | Editors and viewers with scroll bars at the edges |
| Tool palette or inspector | `B_FLOATING_WINDOW` (floating look, `B_FLOATING_APP_WINDOW_FEEL`) | Tools that act on the front document. Hidden while the app is in the background |
| Modal dialog | `B_MODAL_WINDOW`, or `B_MODAL_SUBSET_WINDOW_FEEL` with `AddToSubset(parent)` | Rare: when continuing without an answer would lose data. In air/OS prefer a **sheet** (below) |
| Bordered or borderless | `B_BORDERED_WINDOW`, `B_NO_BORDER_WINDOW_LOOK` | Splash screens and custom popups only |

- About 90 % of windows are titled or document windows. Modal windows are
  rare. `B_MODAL_ALL_WINDOW_FEEL` and `B_FLOATING_ALL_WINDOW_FEEL` are for the
  system, such as a shutdown confirmation.
- Useful flags:
  - `B_ASYNCHRONOUS_CONTROLS`: always set it on a window with controls.
  - `B_AUTO_UPDATE_SIZE_LIMITS`: the layout sets the minimum and maximum size.
  - `B_QUIT_ON_WINDOW_CLOSE`: on the last window of a single-window app.
  - `B_CLOSE_ON_ESCAPE`: on auxiliary panels and dialogs.
  - `B_NOT_ZOOMABLE`: on utilities.
  - `B_NOT_RESIZABLE`: only when the content truly cannot grow, such as a
    fixed form.
- **Title:** the main window includes the app name, or the document name for
  a document window. The first new document is "Untitled", then "Untitled 2".
  A window opened from a menu item takes the item's name without the
  ellipsis. Never leave a tab empty.
- **Size:** the initial size shows everything without crowding. The minimum
  size is the smallest that still works: let the layout compute it
  (`B_AUTO_UPDATE_SIZE_LIMITS`), or call `SetSizeLimits()`. Don't block
  resizing without a reason. Document windows open large enough for the
  document, or as much of it as fits.
- **Placement:** the first window is centered, or a little above center
  (`CenterOnScreen()`). Each new document window cascades from the last one
  by the tab height. Save the frame on close and restore it, clamped to the
  current `BScreen(window).Frame()`: the screen or its scale may have
  changed, and restoring on a smaller screen must not lose the window.
- **Zoom:** a document window zooms to show its content, up to the screen. A
  utility window doesn't zoom. Override `Zoom(origin, width, height)` to
  pick a content-fitting size.
- **Minimize:** main and document windows can minimize. Utility and
  secondary windows can close but not minimize.
- **Closing:** `QuitRequested()` decides. Ask about unsaved changes (see
  "Save changes?" below), and never ask "Are you sure you want to quit?".
  Closing the last window of a single-window app quits it.
- **Multiple windows:** open a new window only where working side by side
  helps, such as a compose window or a second document. Offer "Open in new
  window" as a choice, not as the default.
- **Click-through** (`B_WILL_ACCEPT_FIRST_CLICK`) is only for monitors,
  helper panels and Deskbar-style utilities.

## The menu bar

Every window with commands has a `BMenuBar` across the top. Build it with
`BLayoutBuilder::Menu<>`. Order the menus from general to specific, with Help
at the trailing end:

`File` (or the app name, for a non-document app) · `Edit` · `View` ·
app-specific menus · `Window` (only if the app has several windows) · `Help`

Standard items, with Command (`B_COMMAND_KEY`) shortcuts. Leave out what
does not apply, but don't move what remains.

**File**

| Item | Shortcut | Notes |
| --- | --- | --- |
| New | N | Add an ellipsis only if a dialog asks first |
| Open… | O | |
| Open recent ▸ | | Up to 10 files, newest first, by name (`BRecentFilesList::NewFileListMenu`) |
| (separator) | | |
| Close | W | Closes the window. In a tabbed window, "Close tab" takes W and "Close window" Shift+W |
| Save | S | No dialog, unless the document is new. No ellipsis |
| Save as… | Shift+S | Always a dialog |
| Revert | | Disabled while there are no unsaved changes |
| Export to… / Import from… | | For lossy or foreign formats |
| (separator) | | |
| Page setup… / Print… | – / P | |
| (separator) | | |
| Settings… | , | Or in a Settings menu, as Terminal does |
| About ‹App› | | Here, unless there is a Help menu |
| Quit | Q | Always last, after a separator |

**Edit**

| Item | Shortcut | Notes |
| --- | --- | --- |
| Undo ‹action› | Z | Name what it undoes: "Undo typing", "Undo delete". View changes are not undoable |
| Redo ‹action› | Shift+Z | |
| (separator) | | |
| Cut / Copy / Paste | X / C / V | `B_CUT`, `B_COPY` and `B_PASTE` go to the focus view |
| Delete | | Use the Delete key in lists |
| Select all | A | `B_SELECT_ALL` |
| (separator) | | |
| Find… / Find again / Find previous | F / G / Shift+G | Find hides its window once the search is set |
| Replace… | R | StyledEdit's choice. Its "Replace same" uses T |

**View** holds show/hide toggles with checkmarks (toolbar, sidebar, status
bar), zoom (Command+plus, Command+minus, Command+0), sort order, and full
screen. **Help** holds "‹App› help" (opens HTML or text in a window or the
browser, never in an alert), the website, and About.

Menu rules:

- Item names are short and sentence case. Use a verb for a command and a noun
  for a toggle or a choice. A menu called File holds no Copy.
- Group related items with separators, about five to seven per group. Keep
  clipboard items apart from undo.
- Use submenus sparingly, and only one level deep. A submenu with six or more
  items deserves its own menu.
- Use a checkmark (`SetMarked`) for toggles, and a radio set
  (`SetRadioMode(true)`) for one-of-many. Don't rename an item to show its
  state, unless the name reads as the action ("Show toolbar" / "Hide
  toolbar" is acceptable; be consistent).
- Disable rather than hide. Update the enabled and marked states in
  `MenusBeginning()`, or whenever the state changes.
- Shortcuts:
  - `BMenuItem(label, message, 'S', B_SHIFT_KEY)`. Never repurpose a
    standard key.
  - Option combines with Command for a related variant.
  - The menu item, the toolbar button and `AddShortcut()` all send the
    same `what`.
- Point `SetTargetForItems()` at the handler, or let items reach the window.
  App-level commands (New, Quit, About) go to `be_app`.

## Context menus

- Open with a secondary click on `MouseDown`
  (`B_SECONDARY_MOUSE_BUTTON`), or with the Menu key. Use a
  `BPopUpMenu` with `Go(screenPoint, true, false, true)` (items deliver
  their messages, asynchronously).
  Target the clicked item, and select it first.
- List only the most likely commands for that item, in at most three groups.
  Each must also be reachable from the menu bar. Hide items that don't apply
  (Cut, Copy and Paste excepted, which are disabled instead). Put
  destructive items last. Don't show shortcuts in context menus.

## Toolbars

`BToolBar` (`headers/private/shared/ToolBar.h`, `libshared.a`), or a row of
`BButton`s with icons (`SetIcon`), for the few most frequent commands:

- Each button has a tooltip naming the command and its shortcut, and an
  accessible name. Each also has a menu item.
- Group the buttons as leading navigation, then actions, then trailing
  search or status, using no more than three groups.
- Reflect the enabled and pressed state from the same source as the menu.
- Take each symbol from the airos-icons catalog, at 24 units (16 in a compact
  bar), in the text color, made anew on `B_COLORS_UPDATED`. A command without
  an obvious symbol gets a text label instead.
- Don't scroll a toolbar or stack several of them. When narrow, drop the
  least important group or move it into an overflow menu.

## Alerts and the "Save changes?" pattern

`BAlert(title, text, button0, button1, button2, B_WIDTH_AS_USUAL, type)`:

- Button order is left to right. **The last button added is the default**
  (Return). Put the safe, likely action rightmost, Cancel to its left, and a
  destructive choice leftmost: use `B_OFFSET_SPACING` to set it apart, or
  `SetButtonSpacing`. Give Cancel `SetShortcut(index, B_ESCAPE)`.
- The type is `B_INFO_ALERT`, `B_IDEA_ALERT`, `B_WARNING_ALERT` (possible
  data loss) or `B_STOP_ALERT` (it failed). Use `B_EMPTY_ALERT` rarely.
- Text: one statement of what happened, then what to do. The button labels
  are the verbs of the result: "Save", "Don't save", "Cancel"; "Replace",
  "Keep both". Use "OK" only for a purely informational alert. Avoid
  Yes and No.
- Call `Go(new BInvoker(new BMessage(kMsgSaveReply), this))`, and read
  `"which"` in `MessageReceived`. This is asynchronous and never blocks the
  window thread. Synchronous `Go()` blocks the calling thread: acceptable
  only from `QuitRequested()` on the window's own thread, and even then
  async is better.
- In air/OS an alert opened from a window's thread becomes a **sheet**. It
  slides out under the tab, dims the window, is modal to that window only,
  and moves with it. Call `SetSheetEnabled(false)` only for an alert about
  the whole application.
- Don't alert for things the app can handle, or for routine success
  (show it in place, or use a `BNotification`). Never show an alert at
  launch, and never show two at once.

"Save changes?" on closing a modified document:

```
title: (window title)  text: Save changes to "Report.txt" before closing?
buttons: [Don't save]   [Cancel] [Save]       ← Save is default, Cancel = Escape
```

Return `false` from `QuitRequested()` and post the async alert. On "Save",
save, then `PostMessage(B_QUIT_REQUESTED)` again. Remember the answer so the
second pass doesn't ask again. When quitting with several documents
modified, ask for each in turn and bring each window to the front.

## Sheets, panels and secondary windows

- **Sheets** (air/OS). `BFilePanel::Show()` and `BAlert::Go()` from a
  window's thread attach to that window. Any `BWindow` can become one with
  `SetSheetParent(parent)` before `Show()`, which suits a short task tied to
  the document, such as an export options form. A sheet has no tab and can't
  be moved; Escape or Cancel dismisses it. A window has one sheet at a time.
  See `docs/airos/SHEETS.md`.
- **File panels** (`BFilePanel`): reuse one panel per window and remember
  the last folder, falling back to Home. Filter with a `BRefFilter`, but keep
  files without a MIME type visible. Suggest a file name when saving
  (`SetSaveText`). The panel's title matches the command: "Open", "Save as",
  "Export".
- **Settings window:**
  - One instance only; bring it to the front if it is already open.
  - Changes apply at once, with **Revert** (back to how the window opened)
    and **Defaults** buttons at the bottom.
  - Use a `BTabView`, or a list of categories beside a card view, only
    when there are more groups than fit.
  - Include only settings that matter. No "Confirm quit".
- **Find window:** set the terms, then hide it and search. Matching ignores
  case by default, with a "Case sensitive" check box. Offer regular
  expressions only in programmer tools. Find again (Command+G) works
  without the window.
- **Inspector or info:** use a floating window that follows the selection,
  titled with a short noun. Use a normal window for an info window that does
  not follow the selection.
- **About:** show the program's name, version, a one-line description,
  copyright and authors. No tabs and no full license text (link to it). It
  closes with Command+W.

## Notifications and status

- Report long-running completion with a `BNotification` (`B_INFORMATION_NOTIFICATION`,
  `B_IMPORTANT_NOTIFICATION`, `B_ERROR_NOTIFICATION`, `B_PROGRESS_NOTIFICATION`) when the window may be
  hidden. Keep notifications rare and meaningful.
- Show status that persists inside the window: a status bar
  (`BStringView`), an inline message under the field, or an empty-state
  explanation. Show progress with `BStatusBar`, which needs a label and
  determinate progress where the work is countable.
- Show the state of a long operation where it happens: a disabled button
  reading "Connecting…", or a progress bar in the row.
