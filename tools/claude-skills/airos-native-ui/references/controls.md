# Choosing and using controls

First pick a control by the interaction it supports, and only then think
about how it looks. Public classes are in `headers/os/interface`. The
private ones still ship in libbe or libshared.a, and system apps use them
freely; an app built from outside the tree adds the private header path, as
noted below.

## Chooser

| Need | Be API | Apple equivalent | Notes |
| --- | --- | --- | --- |
| Run a command now | `BButton` | Push button | A verb label. Make the default with `MakeDefault(true)` / `SetDefaultButton`, one per window. Icon buttons get `SetIcon()` plus a tooltip (symbols: airos-icons skill). |
| Turn one setting on or off | `BCheckBox` | Checkbox (switch for emphasis) | The label states the "on" meaning. Use `B_CONTROL_PARTIAL` for a mixed parent. Never use it as an action button. |
| Choose one of 2–5 visible options | `BRadioButton` group | Radio group | Set a default. More than about 5–6 options → `BMenuField`. |
| Choose one of many, or save space | `BMenuField` + `BPopUpMenu` (radio mode), or `BOptionPopUp` | Pop-up button | The label is on the left and the choice shows in the field. Add a "Custom…" item for rare extras. |
| Run one of several related commands | A `BButton` that opens a `BPopUpMenu`, or a menu-bar menu | Pull-down button | Only with three or more items. Mark destructive items and confirm them. |
| Enter one line of text | `BTextControl` | Text field | Label plus field. `SetModificationMessage` for live filtering. Use `TextView()->DisallowChar()` for characters that are never valid. Size it to the expected input. |
| Enter several lines of text | `BTextView` in a `BScrollView` | Text view | `SetStylable`, undo with `SetDoesUndo(true)`. Pad the text rect. |
| Search or filter | `BTextControl` with live modification at the top of the list it filters | Search field | Filter as the user types. Escape clears the filter. Keep the selection when the item is still visible. |
| Enter a number | `BSpinner` / `BDecimalSpinner` (private `Spinner.h`, libbe) or `BTextControl` with validation | Stepper + field | Show units. Clamp, and explain the range inline. |
| Choose an approximate value in a range | `BSlider` | Slider | Label the ends with `SetLimitLabels`, add ticks for discrete steps, and show the live value with `UpdateText()`. Never use it for progress. |
| Set paired audio levels | `BChannelSlider` | – | Media apps. |
| Choose a color | `BColorControl`, or a swatch that opens it | Color well | Accept color drops (`B_PASTE` with `RGBColor`). |
| Choose a date or time | `BPrivate::DateEdit` / `TimeEdit` (`DateTimeEdit.h`), `BPrivate::BCalendarView` (private shared, libshared.a) | Date picker | Format by locale (`BDateFormat`). |
| Select from a list | `BListView` in a `BScrollView` | Table, one column | Single or multiple selection. Invoke on double-click or Return. Sort the list. Not for 3–4 items (use radios) or thousands (add search). |
| Show a hierarchy | `BOutlineListView` | Outline view | Remember which items are expanded. |
| Show records with attributes | `BColumnListView` (private `ColumnListView.h`, libbe) | Table, multi-column | Click a header to sort, with resizable and hideable columns. Save the column state with `SaveState`. |
| Show distinct views of one subject | `BTabView` | Tab view | 2–6 tabs, noun labels, no nested tabs. Don't put OK or Cancel inside a tab, and don't use tabs for modes. |
| Switch content in code | `BCardView` / `BCardLayout` | – | For wizards and empty, loading and content states. |
| Place two panes side by side | `BSplitView` (or `BLayoutBuilder::Split`) | Split view | Set a minimum width per pane, save the divider positions, and collapse the less important pane at narrow widths. |
| Group related controls | `BBox` with a label, or a bold heading plus spacing | Box or group | Don't nest boxes, don't box a single control, and don't box the whole window. Whitespace often suffices. |
| Separate sections | `BSeparatorView` (optionally labelled) | Separator | |
| Show a static label or value | `BStringView` | Label | See the width trap in `layout-text-color.md`. Use a read-only `BTextView` for text people may copy or that wraps. |
| Show progress | `BStatusBar` (determinate), `BarberPole` (private shared) for indeterminate | Progress indicator | Label it with what and how much. Don't use it as a separator. |
| Show a toolbar | `BToolBar` (private shared, libshared.a) | Toolbar | See `windows-menus-dialogs.md`. |
| Show a hint on hover | `SetToolTip("…")` | Help tag | A hint only, never essential information. Include the shortcut. |
| Draw custom content | A `BView` subclass | Custom view | Plots, maps, canvases. Draw with `ui_color()` roles, give it a minimum size, and make it navigable if interactive. |
| Show a picture | A `BView` that draws a `BBitmap` (`DrawBitmap` with `B_FILTER_BITMAP_BILINEAR` when scaled), `BIconUtils` for HVIF | Image view | Decorative only. Use a button when it is clickable. |

## Per-control rules

**Buttons**
- Use the preferred size (`GetPreferredSize`/layout). Don't make buttons huge
  or tiny, don't leave them blank, and don't change the label font.
- Dialog buttons sit at the bottom trailing edge. The default is rightmost,
  Cancel to its left, and a destructive choice apart on the left. Equal
  widths look best in a row.
- A button whose action opens more UI has an ellipsis ("Add…").
- Don't use one button for opposite actions unless its label changes
  ("Start" / "Stop").
- While the command runs, disable the button or change its label
  ("Connecting…"). Never let a double click run the command twice.

**Check boxes and radio buttons**
- Use the label as the hit target. Indent dependent options under their
  parent, and disable them when the parent is off.
- Radios in a group are aligned vertically. Each group has a label or
  heading.
- A check box applies immediately in a settings window. In a dialog it
  applies on OK.

**Text fields**
- Keep a persistent label: placeholders vanish and are not labels. Align the
  labels of a form with `BTextControl::CreateLabelLayoutItem()` and
  `CreateTextViewLayoutItem()` in a `BGridLayout` column pair.
- Validate when focus leaves the field, or when the value commits, not on
  every keystroke. Show the error next to the field (a red `BStringView`
  with an icon or text), never only as an alert.
- Don't cap the length without a reason. Allow paste. For a secret field,
  call `HideTyping(true)` on its text view.
- Tab order follows reading order: top to bottom, then leading to trailing.

**Lists and tables**
- Selection is not focus: a list keeps its selection when it loses focus.
  Draw the selection with `B_LIST_SELECTED_BACKGROUND_COLOR` and
  `B_LIST_SELECTED_ITEM_TEXT_COLOR`.
- Single click selects. Double click or Return opens
  (`SetInvocationMessage`). The selection message is
  `SetSelectionMessage`.
- Delete or Backspace removes items, through the same command as the menu,
  with Undo.
- In a list that refreshes live, keep the selection and the scroll position
  by stable identity, not by index.
- Empty states: show a short sentence centered in the list ("No messages",
  "Drop files here to add them"), not a blank white rectangle.
- Use the middle ellipsis for long names
  (`TruncateString(&s, B_TRUNCATE_MIDDLE, width)`) so both ends stay
  visible, and give the full value in a tooltip.

**Sliders**
- Use them for things the person judges by feel: volume, zoom, opacity, mouse
  speed. The maximum goes right (or top). Pair one with a field when exact
  values matter.
- Send the final value with `SetMessage` and live changes with
  `SetModificationMessage`. Apply live changes cheaply.

**Tabs**
- Each tab is self-contained: controls act only on that tab's content. Labels
  are nouns. Never scroll a form inside a tab: give the window the height
  instead, or split it.

**Scroll views**
- Use `BScrollView(name, target, flags, horizontal, vertical, B_FANCY_BORDER
  or B_PLAIN_BORDER or B_NO_BORDER)`.
- Set the range and steps after the content changes. Update the range
  before you scroll to a new end, or `ScrollTo` clamps to the old range.
- Never nest two scroll views on the same axis. Never scroll a form: scroll
  documents and lists.

**Group boxes and headings**
- System preference panels mostly use whitespace and bold headings. Use a
  `BBox` with a label when a group needs a strong boundary, such as two
  related but independent sections side by side.

## Custom views

When no standard control fits (charts, timelines, a map, a canvas):

- Set `B_WILL_DRAW` (plus `B_FULL_UPDATE_ON_RESIZE` if the whole picture
  depends on the size), and `B_FRAME_EVENTS` if you need `FrameResized`.
- Draw only in `Draw(updateRect)` and call `Invalidate()` to request it.
  Never draw from another thread. To animate, use a `BMessageRunner` or
  `Pulse()`.
- Use `SetViewUIColor(B_PANEL_BACKGROUND_COLOR)` (or the document or list
  role) and `SetHighUIColor` / `SetLowUIColor` for text, so appearance
  changes follow automatically. Derive series colors from a small palette
  checked against both light and dark backgrounds.
- Size from font metrics: `GetFontHeight()`, `StringWidth()`, and
  `be_plain_font->Size()` multiples. Override `MinSize()` and
  `PreferredSize()` (or set explicit sizes). A view without a layout
  otherwise reports its *current* bounds as its minimum, and the window can
  never shrink.
- If it is interactive: make it `B_NAVIGABLE`, handle `KeyDown` for arrows,
  Space, Return and Home/End, draw focus with
  `keyboard_navigation_color()` when `IsFocus()`, and give it an accessible
  name and value (`BAccessible::SetName`, private `Accessible.h`).
- For hit testing, a click target is at least about 16 px at 100 % (scaled
  with the font). Use `SetMouseEventMask(B_POINTER_EVENTS)` inside
  `MouseDown` for drag tracking. Don't keep `SetEventMask(B_POINTER_EVENTS)`
  permanently: it delivers clicks from other windows, including the view's
  own pop-up menus.
- Give units, axis labels and a legend. Values that matter must be readable
  without color: use a label, a pattern or a marker shape.
