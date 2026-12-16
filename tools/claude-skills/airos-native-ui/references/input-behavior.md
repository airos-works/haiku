# Behavior: messages, threads, keyboard, mouse, data

## Commands are messages

- Define one `what` code per operation (`enum { kMsgSave = 'save', … }`).
  Menu items, toolbar buttons, keyboard shortcuts and scripting all send
  that same code, and a single `case` in `MessageReceived()` performs it.
  Always call the base class for unknown codes.
- Targets: a `BControl` or `BMenuItem` with no target sends to its window
  (`BControl::AttachedToWindow` sets it). To send elsewhere, call
  `SetTarget()` **after** the view is attached (in `AttachedToWindow()`), or
  `SetTargetForItems()` on a menu. App-wide commands target `be_app`.
- Reflect state in every entry point. When a command is unavailable, disable
  its menu item, its button and its shortcut together (the disabled menu
  item blocks its shortcut). Update the checked state of toggles in both the
  menu and the toolbar.
- Controls add `"when"` and `"source"` to their messages. Read the new value
  from the source (`BControl::Value()`) or from `"be:value"`.
- Messages that an assistive agent caused carry `be:agent` = true (air/OS
  accessibility bridge). Treat them like user input, but don't let them get
  past confirmation the app requires from a person: mark such controls with
  `BAccessible::SetConfirmation()`.

## Threads

- Every `BWindow` is a looper thread (`w>Title`). Everything in its hooks
  (`MessageReceived`, `Draw`, `MouseDown`, `FrameResized`) blocks drawing
  and input for that window while it runs.
- Do network, disk scanning, decoding, sampling and process launching on a
  worker thread (a `BLooper`, `std::thread`, or `spawn_thread`). Post results
  back with `BMessenger(window).SendMessage(&msg)` and apply them in
  `MessageReceived`. Or share a snapshot under a `BLocker`, then post a
  notification.
- Give each result the generation or stable ID of its request, and drop
  stale replies (the user typed again, or selected a different item).
- Lock before touching a window from another thread
  (`if (window->LockLooper()) { …; window->UnlockLooper(); }`). Better: just
  post a message.
- Never call synchronous `BAlert::Go()`, `BMessenger::SendMessage(…, &reply)`
  to a busy app, or `wait_for_thread` on the window thread.
- Distinguish **loading**, **empty**, **failed**, **stale** and **valid
  zero** in the UI: a spinner or skeleton, an explanation, an inline error
  with Retry, a "last updated" time, and "0". Never show 0 for unknown.
- A periodic refresh uses a `BMessageRunner` to the window, not a busy loop
  or a `Pulse()` with a long body.

## Keyboard

| Keys | Meaning (air/OS) |
| --- | --- |
| Tab / Shift+Tab | Next or previous navigable view (`B_NAVIGABLE`) |
| Option+Tab | Next navigation group (`B_NAVIGABLE_JUMP`: boxes, tab views). Also leaves a text view that takes Tab itself |
| Control+Tab | Deskbar's Switcher (apps). Not available to apps |
| Return / Enter | The window's default button (`SetDefaultButton`) |
| Escape | Cancel a dialog or sheet, close a `B_CLOSE_ON_ESCAPE` panel, clear a search field, cancel a drag or edit |
| Space | Toggle or press the focused control |
| Arrows, Home, End, Page Up/Down | Move within the focused list, slider, text or canvas |
| Command+W / Command+Q | Close the window (built-in, unless `B_NOT_CLOSABLE`) / quit the app (built-in) |
| Command+X/C/V/A | Cut, copy, paste and select all, sent to the focus view (built-in) |
| Command+Control+M / Z / H / F / B | Minimize, zoom, hide app, to front, to back (built-in: don't reuse) |
| Command+F1…F12 | Switch workspaces (system) |
| Menu key, Shift+F10 | Context menu for the focus (support both) |

- Command (`B_COMMAND_KEY`) is the shortcut modifier. On a PC keyboard it is
  the Alt key by default. Shift and Option form variants. Don't build app
  shortcuts from Control: Control combinations belong to the system and to
  terminals.
- Standard app shortcuts: N, O, S, Shift+S, P, W, Q, Z, Shift+Z, X, C, V,
  A, F, G, Shift+G, the comma (Settings), plus and minus (zoom). Never give
  these keys other meanings. Add custom shortcuts only for the most frequent
  commands, and always show them in a menu.
- **Focus:** set the initial focus deliberately: the first field of a form,
  the list in a browser, the document in an editor. `MakeFocus()` in
  `MouseDown()` for custom views that take keys. The focus indicator is
  drawn in `keyboard_navigation_color()`. Don't steal focus when data
  arrives.
- **Tab order** follows the layout: reading order within a group, then group
  by group. The order follows the view tree, so build the tree in visual
  order (a layout that reorders views visually confuses Tab).
- **Default button:** use it for the safe, likely action only. Never make a
  destructive action the default. In a form, Return in a single-line text
  field triggers the default button.
- **Type-ahead:** lists let people type to jump to a match. Arrow keys move
  the selection, and Return opens the item.
- `BTextView` already implements editing keys, word movement
  (Option+arrows), the clipboard and undo. Don't intercept them.

## Mouse and touchpad

- Single click selects or activates. Double click opens or invokes.
  Secondary click opens the context menu. A primary drag selects, moves or
  scrolls content. Avoid chords, triple clicks with other buttons, and
  modifier drags as the only way to do something.
- The wheel scrolls (Shift for horizontal). Command+wheel zooms, Option+wheel
  scrolls by a page, and Control+wheel changes the font size where that
  makes sense. Touchpads send precise wheel deltas
  (`be:wheel_pixel_delta_x/y`, `be:wheel_phase`). Use them for smooth
  scrolling in custom views instead of whole steps.
- Hover feedback (highlight, cursor change, tooltip) helps, but nothing may
  depend on it: touch and keyboard users never hover.
- Cursors: use the system cursors (`BCursor(B_CURSOR_ID_…)`), I-beam over
  text, and the grab hand for panning. Custom cursors are rare, with an
  obvious hot spot.
- Drag tracking: inside `MouseDown`, call
  `SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS)` to receive
  moves and the up event outside the view. It ends at mouse-up.
- Fitts's law: put frequent targets near where the pointer already is, make
  them large enough, and use screen edges for always-present controls.

## Drag and drop

- **Source:** in `MouseDown`/`MouseMoved`, once the pointer has moved past
  a few pixels, build a `BMessage` (`B_SIMPLE_DATA` with `"refs"` for files,
  or `B_MIME_DATA` with typed data and `"be:types"` for negotiated drags) and
  call `DragMessage(&msg, bitmap or rect, this)`. Show an image of the item,
  or a rectangle the size of the selection.
- **Target:** accept the most likely sources: Tracker files (`"refs"`
  `entry_ref`s, several allowed), text (`text/plain`), colors, and your own
  app's items. In `MouseMoved` with a drag message, show where the drop will
  land (an insertion line in lists or text, a highlighted cell or target).
  Handle the drop in `MessageReceived` when `WasDropped()`, using
  `DropPoint()`.
- Let people reorder lists by dragging, but also offer menu commands or
  keyboard moves.

## Clipboard

```cpp
if (be_clipboard->Lock()) {
	be_clipboard->Clear();
	BMessage* clip = be_clipboard->Data();
	clip->AddData("text/plain", B_MIME_TYPE, text, length);
	be_clipboard->Commit();
	be_clipboard->Unlock();
}
```

Offer rich and plain variants together (styled text adds
`application/x-vnd.Be-text_run_array`). Give large data as a temporary file
in `"refs"`. Make Paste name what it will paste when the type is ambiguous
("Paste image"), and disable it when nothing usable is there (watch with
`be_clipboard->StartWatching`).

## Undo

- Every edit is undoable, with Command+Z and Shift+Command+Z. Name the
  action in the menu ("Undo rename"). Keep a command stack of inverse
  operations, and group typing into one step.
- Prefer Undo to confirmation. Delete at once, and offer Undo in the menu, or
  in a transient bar for operations that left the view. Confirm only when
  the deletion is permanent (outside the Trash, or remote).
- View changes (zoom, scrolling, selection, window size) are not undo steps.

## Persistence

- Settings live in a flattened `BMessage` in `B_USER_SETTINGS_DIRECTORY`
  (`find_directory` or `BPathFinder`): one file named after the app, or a
  folder for several. Read them in the app constructor and write on quit and
  on change. Write atomically (write a temporary file, then rename). If the
  file is unreadable, keep it untouched, start from defaults, and say so.
- Save window frames, splitter positions, column widths, sort order, the last
  folder and the selection, keyed by window type or document. Validate on
  restore: clamp to the screen, ignore impossible sizes.
- Documents carry their state in attributes where it belongs to the file
  (window frame, caret position).

## Accessibility (air/OS bridge)

- Standard controls expose role, name, value and state automatically. You
  must name:
  - icon-only buttons: `BAccessible::SetName(button, B_TRANSLATE("Back"))`,
    from private `Accessible.h`;
  - custom views: either `SetName`, or a `BAccessible` subclass attached
    with `BAccessible::Attach(view, node)` that publishes the children,
    values and actions.
- Announce important asynchronous changes: `BAccessible::Announce("Download
  complete")`.
- A control without a label falls back to its tooltip, then to the
  `BStringView` just before it. Give controls real labels.
- Check the tree with the `ui_tree` MCP tool or
  `accessibility_tree_test --dump <signature>`. Everything a person can do
  with the mouse must be doable through it, and by keyboard alone.
- See `docs/airos/ACCESSIBILITY.md`.
