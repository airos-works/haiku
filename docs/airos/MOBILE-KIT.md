# Mobile Kit

Mobile Kit lets one running Be application present a touch layout in air/OS Mobile and its usual layout on the desktop. Include `<MobileKit.h>` and link with `libbe`. The kit uses native controls, fonts, layout coordinates and interface colors. The active presentation follows MobileShell, including when it is started manually. A folded machine configured to keep its desktop continues to use the desktop layout.

## Declare support in the executable

Put this resource alongside the application's signature and launch flags in its resource definition.

```rdef
resource(1, "Mobile Kit") #'MOBV' $"01";
```

A packaging tool can make the same declaration with `BMobileKit::DeclareSupport(resources)` on a writable `BResources` and call `resources.Sync()`. Declare support when building the executable. Package files are read-only once installed. `BMobileKit::SupportsMobileView(ref)` reads the versioned resource even when the program has never run. The launcher checks it while scanning the application and preferences directories and again before launch.

## Adapt a window

Build the ordinary window at its usual desktop frame. At the end of the primary window constructor, after its controls and model exist and before the first Show(), call

```cpp
BMobileKit::PrepareWindow(this, [this](bool mobile) {
    SetMobileView(mobile);
});
```

In a running shell this registers the desktop frame and look for restoration, calls the supplied function on the window's thread, then fits the borderless window between the system panels. On the desktop the constructor keeps the layout it built. Dialogs can use ordinary modal or subset windows. The shell leaves dialogs alone unless they called `PrepareWindow`; one that did and is already open when the shell starts is adopted then, as `PrepareWindow` leaves a message filter on the window that answers the shell's question (copies of the header from before December 2026 lack it).

Handle mode changes on the same window looper. A window can receive the same mode more than once, including after the shell recovers.

```cpp
void
ReaderWindow::MessageReceived(BMessage* message)
{
    if (message->what == BMobileKit::B_MOBILE_VIEW_CHANGED) {
        SetMobileView(message->GetBool("mobile", false));
        return;
    }
    BWindow::MessageReceived(message);
}

void
ReaderWindow::SetMobileView(bool mobile)
{
    if (mobile == fMobile)
        return;
    fMobile = mobile;
    fChrome->CardLayout()->SetVisibleItem(mobile ? 1 : 0);
}
```

In this example `fMobile` starts false and `fChrome` contains two toolbars above a shared document view. Keep the browser tabs, playback engine, selection and document in the same objects across transitions. Keep the last desktop geometry for preferences saved while mobile. Let the shell update the frame when the keyboard opens or the work area changes. Configure size limits and layout maxima so the main view can fill that area.

A primary window with `B_FLOATING_ALL_WINDOW_FEEL`, such as a full-screen movie player, can identify itself by replying to `B_MOBILE_WINDOW_QUERY` with a `B_REPLY` containing boolean `"primary"` set to true. Return it to normal feel while mobile so the home screen can minimize it.

## Build the touch layout

| Element | API and behavior |
| --- | --- |
| App bar, bottom navigation, media transport | Use a `BMobileKit::Bar` and its `AddAction(name, label, message)`. Put an address field, search field or progress view in the bar with `GroupLayout()->AddView()`. |
| Drill-down and back | `NavigationView::Push(page)` displays a new page and keeps earlier views alive. `Back()` removes the top page and returns false at the root. Wire a Back action to it. Use a `BCardView` to keep peer destinations alive when switching tabs. |
| Buttons, search, forms and settings | `Action`, `TextField`, `Toggle` and `Slider` create native Be controls and take ordinary BMessages. A text field participates in the shell keyboard and edit menu. `TouchTarget(control)` sizes another native control for touch. |
| Lists, grids and scrolling | Use `ListItem` in a BListView for font-scaled rows. `Scroll(name, content)` provides native vertical scrolling. Lay out image cards with BGridLayout and use the same touch target dimensions for hit testing. |
| Pickers and overflow menus | Construct `ActionSheet(owner, title)`, call `AddAction(label, message)` for each choice, then `Open()`. The scrollable sheet accepts taps and keyboard invocation and sends the original message to its owner. Cancel and Escape dismiss it. It stays on its owner's bottom edge when the owner's frame changes, as when the shell's keyboard goes away or the screen turns. Keep a BMessenger to dismiss transient UI when switching presentations. |
| Dialogs, feedback and progress | Use BAlert or a modal subset BWindow for confirmation, BStatusBar for determinate work and BStringView for status. Set custom surfaces to named interface colors so Appearance changes apply. |

A newly allocated control or page belongs to its parent once added. An action control owns the BMessage pointer supplied to it. A sheet copies each action message. `TargetSize()` gives custom controls the same minimum tap size as the kit's controls. Text, focus, keyboard shortcuts and control messages follow Interface Kit conventions.

The system Open, Save and folder-selection panels adapt automatically. Use the ordinary `BFilePanel` API with the same file filters, node flavors and result messages as on the desktop. In the tablet grid, tap a folder to enter it or use Up to go to its parent. For a directory-only panel, Open chooses the current folder when nothing is selected.

## Touch surfaces and commands

Mobile Kit draws its controls in the style of the Palm Pre's webOS. A rounded slate strip carries the page title at the leading edge. A row of tabs forms a single command group at the bottom. Section names interrupt a thin rule in lists, forms and grids. Teal marks active controls, and a switch shows its state with both a label and the position of its inset thumb.

The version 2 class names and the `Skin` fields remain available. The panel colour chooses the light or dark palette. `SetWindowSkin` can override it per window, and `SetTint` gives active controls a different accent. Use `B_TRANSPARENT_COLOR` to reset the tint. Rebuild applications to pick up these drawings. Applications that carry the header should update their copy as well.

| Element | API and behavior |
| --- | --- |
| Bars | `MetalBar(name, B_MOBILE_TOP_BAR or B_MOBILE_BOTTOM_BAR)` adds a toolbar with a fine edge towards the content. Its controls share the background through `FillBarBehind`. Use nested `BLayoutBuilder` groups, not plain group views, to arrange controls inside it. |
| Tabs and transport | `SegmentedControl(name, message, momentary)` joins segments with labels or glyphs. As a selector, `Value()` is the selected index and a tap invokes the message with `"index"`; `Select(index)` changes the selection without invoking. A momentary control keeps no selection and sends each segment's own message (`AddSegment(NULL, B_GLYPH_NEXT, new BMessage(...))`). `SetSegmentGlyph` swaps Play for Pause. |
| Buttons | `MetalButton(name, label, message, shape, glyph)` with `B_ROUNDED_BUTTON`, `B_PILL_BUTTON` or `B_BACK_BUTTON` (a directional chevron and the previous page name). |
| Media display | `NowPlayingDisplay` shows the cover, title between artist and album, elapsed and remaining time, a scrubber with a playhead, and repeat and shuffle. Feed it `SetArtwork` (copied), `SetText`, `SetProgress(position, duration)` in microseconds, `SetRepeat(0, 1 or 2)` and `SetShuffle`. `SetMessage(part, message)` reports a finished scrub (`"fraction"`, `"position"`), and taps on the cover, repeat and shuffle. A finger dragged along the scrubber in tablet mode arrives as touch scrolling (`"be:wheel_pixel_delta_x"`, never a press); the playhead follows it and the scrub is reported when the finger lifts. `SetIdleText` names the app while nothing plays. A subclass can give the scrubber its own look by overriding `DrawScrubber(track, fraction)`. |
| Level | `MetalSlider` is a volume slider from 0 to 1000 with speaker glyphs. Its modification message follows the knob, its message is sent on release, and `IsTracking()` tells a player not to move it under the finger. A finger dragged along it in tablet mode arrives as touch scrolling, not as a press: the knob follows the finger's pixels from where it was and the message goes when the scroll phase ends. A mouse wheel moves it a step a notch. |
| Search | `SearchField(name, placeholder, message)` sends the message with `"text"` as the text changes and again on Enter. `SetText` does not send it. The inner BTextView brings up the shell keyboard. |
| Frame and page | `WoodFrame(name, content)` holds one view between narrow page gutters; `SetRails(false)` makes it a plain container, so the desktop layout can keep it. Call `ColorsChanged()` on `B_COLORS_UPDATED`. `DrawPage(view, view->Bounds(), update)` paints the background of a grid, and `CurrentSkin().pageText` and `pageSecondary` colour the captions on it. |
| Covers | `DrawReflection(view, bitmap, rect, depth, floor)` mirrors a picture onto the floor below it, fading out, for a cover on a dark stage (`CurrentSkin().stage`). |
| Glyphs and colours | `DrawGlyph(view, glyph, rect, color)` draws transport, repeat, shuffle, back, search, clear, speaker and note symbols. `CurrentSkin()` returns the palette for custom views, and `ControlHeight()` the visible height of a bar control inside its `TargetSize()` touch area. |

The built-in glyphs use Material Design Icons 7.4.47 from Pictogrammers. The kit embeds the outlines and draws them in the caller’s colour. Applications pick up the artwork when rebuilt with the updated header. Open **Controls → Glyphs** in MobilePlayground to browse the set by name. [Artwork and license](https://github.com/Templarian/MaterialDesign-SVG/tree/v7.4.47)

## Browser and list controls (version 3)

`B_MOBILE_KIT_VERSION` 3 adds toolbar glyph buttons with a count, a row of tabs, a grid of page cards, touch tables with an editing mode, a share sheet and a confirmation toast. Summit's mobile view is the reference application (its `docs/mobile.md`).

| Element | API and behavior |
| --- | --- |
| Window skin | `SetWindowSkin(window, B_GRAPHITE_SKIN)` (or `B_ALUMINIUM_SKIN`, `B_PANEL_SKIN`) gives one window's kit views another palette, for example a private browsing window. Call it with the window locked or before it is shown; the change applies on the window's thread before its next update. `IsDarkSkin()` tells a custom view which set it is drawing with. |
| Glyphs | Browser and list symbols: `B_GLYPH_ARROW_BACK` and `B_GLYPH_ARROW_FORWARD`, `RELOAD`, `STOP`, `ADD`, `PAGES` (open tabs), `BOOK` (bookmarks), `ACTION` (share), `CLOCK` (history), `FOLDER`, `STAR`, `GLASSES` (reading list), `PRIVATE`, `CHEVRON`, `CHECK`, `GLOBE` (a page without an icon), `MORE`, `LOCK` and `DOWNLOAD`. `PagesGlyphFace(rect)` is the front page of `B_GLYPH_PAGES`, where a count fits. |
| Toolbar buttons | `MetalButton` with `B_PLAIN_BUTTON` shows a toolbar glyph with a rounded highlight when pressed. `SetGlyphText("3")` writes a short count inside the glyph (the tab count on `B_GLYPH_PAGES`); `SetHighlighted(true)` keeps the highlight and tints the glyph for a mode that is on. |
| Progress | `MetalBar::SetProgress(fraction)` draws a loading line in the accent colour along the bar's edge towards the content; below 0 (or 1) hides it. |
| Titles | `TitleView(name, title)` draws the page title in the space between toolbar actions. |
| Split view | `SplitView(name, master, detail)` shows both columns on a tablet. On a phone, `ShowDetail(true)` opens the detail and `ShowDetail(false)` brings back the list. `SetDetail(view)` replaces the page and keeps the master attached. An omitted or null detail shows the application's icon. |
| Tables | `TableView` (a `BListView` for `Scroll()`) holds `TableRow`s: a bitmap (copied) or glyph picture, a bold title, an optional detail line and a `B_ROW_CHEVRON`, `B_ROW_CHECK` or `B_ROW_SWITCH` accessory (an ON/OFF switch drawn from `SetSwitch(on)`; a tap sends the row's message and the owner flips the setting). `SetDestructive(true)` centres a red title, for rows such as Clear History. A tap highlights the row and sends its message with `"index"` to the table's target (or the window). `SetHeader(true)` makes a labelled section divider. `SetEditing(true)` gives each row with a delete message a red minus; tapping it shows a red **Delete** button that sends that message. `SetEmptyText` is shown while the table is empty. |
| Card grid | `CardGrid(name, open, close)` lays out cards of open pages: a strip with an icon, a title and ✕ over a picture of the page (both bitmaps copied), two columns on a phone and more on wider screens. A tap opens a card, ✕ closes it, and a finger swiping a card sideways (touch scrolling) slides it off to close it. Messages carry `"id"` and `"index"`. `SetSelected(id)` rings the page on show, `SetAspect(height / width)` matches the pictures, `SetEmptyText(text, glyph)` explains an empty grid (first line as the heading). Without a scroll bar the grid scrolls itself. |
| Tab row | `TabBar(name, select, close)` draws tabs beneath a toolbar. The tab on show is lit with ✕, the others sit back; tabs share the width down to a touch-sized minimum, then the row scrolls sideways. `AddTab(id, title, icon)`, then `SetSelected(id)`. |
| Share sheet | `ActionSheet` opens along the bottom of its window. `AddActivity(label, glyph, message)` puts large glyph buttons in rows at the top, `AddAction(label, message, B_ACTION_DESTRUCTIVE)` a red button in the column, and Cancel is set apart below. Cancel or Escape dismisses it (the sheet is modal: its window takes no taps meanwhile); a long sheet scrolls. Existing `AddAction(label, message)` callers are unchanged. |
| Toast | `ShowToast(window, "Bookmark saved", B_GLYPH_CHECK)` shows a dark square with a glyph and a line in the middle of the window for a moment, without taking the focus. |

The kit is header-only. An application that is built with SDKs older than the air/OS release it targets can carry a copy of `MobileKit.h` and include it by path; `B_MOBILE_KIT_VERSION` tells which version a copy provides.

## Direct touch (version 4)

Under the shell a finger that moves scrolls what is under it, locked to one axis when it starts mostly one way, and a finger held still selects text and brings up the shell's edit menu. On a canvas a finger should draw instead. `B_MOBILE_KIT_VERSION` 4 adds

```cpp
BMobileKit::SetDirectTouch(fCanvas, true);       // the whole view
BMobileKit::SetDirectTouch(fGpuView, canvasRect); // part of it, in its coordinates
BMobileKit::SetDirectTouch(this, true);           // a whole window
```

A finger that comes down inside such a view is a mouse there: the view gets `MouseDown()` where the finger lands, `MouseMoved()` with the primary button down as it moves, in any direction, and `MouseUp()` where it lifts. A finger held still stays pressed: no selection, no edit menu, no secondary click. A tap is a click. Fingers elsewhere in the window scroll and select as before, so put direct touch on the canvas only and keep its scroll bars or a hand tool for panning, or switch it off while a pan or select tool is chosen (`SetDirectTouch(view, false)`). Mice, touchpads and the desktop are not affected.

Call it with the window locked and the view attached (the window's constructor is fine). The kit keeps the shell told of the view's rectangle on the screen as the window moves and resizes, as the layout moves the view, and as it hides and shows, and tells a shell that starts later when it adopts the window. The variant with a rectangle is for a view that draws a whole interface itself, such as the GPU surface of an egui application: call it again whenever the canvas moves within the view, and with an invalid rectangle to switch it off. Switch direct touch off before removing a view; a view that is removed anyway is dropped at the window's next update.

Without a shell, and with a shell or touch filter from before version 4, nothing changes: the finger scrolls as before. A canvas that wants to draw under such a shell too can keep reading the scroll gesture (`be:wheel_phase` and `be:wheel_pixel_delta_*`), as airShot does.

## The controls of a phone (version 5)

Version 5 expands the controls available for phones and tablets (issues #297–#331). **MobilePlayground** (Demos) shows the kit’s controls on five tabs, with a strip at the top that logs the messages they send: open it under the shell to try them with fingers.

| Element | API and behavior |
| --- | --- |
| Switch, sliders, stepper | `Switch` follows a finger dragged across its knob and flips on a tap. `TouchSlider` follows the finger from where the knob was; a desktop `BSlider` does too under the shell. `Stepper(name, message, min, max, value)` repeats while held, speeding up, and greys the end it cannot pass unless `SetWraps(true)`; `GetLimits`. |
| Pickers and calendar | `PickerView` spins wheels with momentum (`AddComponent`, rows, disabled rows), `DatePicker` in date, time and date-and-time modes with a minute interval, `MonthView` a month with event dots. |
| Progress | `ActivityIndicator` (hides when stopped), `ProgressView` (`B_PROGRESS_DEFAULT` and the thinner `B_PROGRESS_BAR`), `ShowHUD` (a spinner, then progress, then a check), and `BeginNetworkActivity()`/`EndNetworkActivity()` for the spinner in the shell's status bar (counted). |
| Pages | `PagedView` follows the finger and settles on a page; `PageControl` dots turn it. |
| Pull to refresh | `ScrollView::SetRefreshMessage` shows a spinner when the list is pulled past the top and let go; `EndRefreshing()`. |
| Text | `TextInput(name, placeholder, message, modification)`: placeholder, `SetGlyph`, `SetBorder(B_TEXT_BORDER_ROUNDED / LINE / NONE)`, a clear button while it has text and the focus, `SetSecure` for passwords. `TextArea` grows from `SetLines(min, max)` lines with its text. |
| Keyboard traits | `KeyboardTraits` (type: default, numbers, number pad, decimal pad, phone pad, email, URL, ASCII, terminal; return key: Go, Search, Send, Done, Next, Join; capitalization: sentences, words, all, none; autocorrect, secure) set with `SetKeyboardTraits(textView, traits)`; the shell's keyboard asks the window in front when a field gets the focus and shows a pad, an @ or / beside the space bar, the word on an accent-coloured return key, and turns shift on where capitals go. `AddKeyboardAccessory(textView, label, message)` puts buttons (Previous, Next, Done) in the keyboard's strip; `AddEditMenuItem(textView, label, message)` adds an item to the shell's edit menu over a selection. `ShowKeyboard`/`HideKeyboard`; `B_MOBILE_KEYBOARD_CHANGED` tells the window the keyboard's frame. |
| Search | `SearchBar(name, placeholder, modified, search, cancel)`: a field in a bar with Cancel while it has the focus and `SetScopes(...)` (a segmented row); messages carry `"text"` and `"scope"`. |
| Navigation | `NavigationController` slides pages in and out, fits the title between the page's `SetLeftItem`/`SetRightItem` and Back (which carries the title of the page below), and sends the appearance hooks; `PopTo`, `PopToRoot`, `SetPages`. A second tap on a lit tab of `TabbedView` pops its stack to the root; tabs take badges and gather into More. |
| Tables | `TableRow` styles (`B_ROW_SUBTITLE`, `B_ROW_VALUE`, `B_ROW_LABEL_VALUE`), badges, wrapped text, footers, a detail button, check marks; `TableView::SetGrouped` (sections as rounded cards), `SetShowsIndex` (the letters down the side), swipe actions (`AddSwipeAction`, Delete), insert rows, reordering by the grips (`SetReorderMessage`, `"from"`, `"to"`), and multiple selection while editing (`CheckedRows`). |
| Grid | `GridView`: sections of tiles with titles, subtitles, badges and a selection mode with checks. |
| Alerts and sheets | `Alert(owner, title, message, style)` with up to two text fields (`B_ALERT_TEXT_INPUT`, `B_ALERT_SECURE_INPUT`, `B_ALERT_LOGIN`), `AddButton(label, message, style, preferred)`, `SetTarget`, then `Go()`; a button sends its message (or `B_MOBILE_ALERT_DONE`) with `"which"` and each field's `"text"`. It stays above the keyboard. `ShowAlert` for one line. A `BAlert` under the shell gets fingertip buttons. `ActionSheet::OpenFrom(view)` is a panel beside the view on a tablet (no Cancel; a tap outside dismisses it), `AddCheckedAction` marks the current choice. |
| Popover, menu button | `Popover(owner, content)` with `OpenFrom(view)`, an arrow to the view, `SetContentSize`, `SetDismissMessage`; a tap outside dismisses it (it is a floating window, so the tap also reaches the owner). An anchor scrolled out of the window puts it in the middle. `MenuButton` opens an action sheet of choices and can show the chosen one. |
| Forms | `FormView`: sections of rounded cards (`AddSection(title, footer)`) with `AddSwitch`, `AddSlider`, `AddChoice` (a menu button), `AddTextField`, `AddValue` (a chevron row), `AddButton` (red for destructive actions) and `AddNote`. `SetTarget` points every control at one handler. `TouchPresentation` is a functor for `PrepareWindow`. |
| Share and pictures | `ShareSheet(owner)`: `SetText`, `SetURL`, `AddFile`, then Copy, Mail (mailto:), Open in (up to four programs for the file's type), Show in Files and the application's own activities; the target gets `B_MOBILE_SHARED`. `ImagePicker(target, message, multiple)` opens the file panel on Pictures, showing only pictures (link `tracker`). `ShowCamera()` opens the system camera preview. Taking a picture saves a PNG in Pictures and delivers it in the same `refs` message. |
| Gestures | `view->AddFilter(new GestureFilter(B_GESTURE_TAP \| B_GESTURE_PAN, target))`: tap, double tap, long press, pan and swipe from the touch filter's scrolling (`be:wheel_phase`, momentum and lift fields), pinch and rotate where the touch screen reports two fingers (`B_MOBILE_TOUCHES`). Messages `B_MOBILE_GESTURE` with `"gesture"`, `"state"`, `"where"` and the gesture's values. Use `AddGesture(view, flags, message, target)` to receive a copy of a custom message. In a window using `PrepareWindow`, a long-press recognizer receives the hold before the shell selects text. The long-press message carries the original row, card, tile or tab index in `"index"`, or -1 when no item was hit. |
| Device | `WindowIdiom` and `IsPhone` describe the presentation. `CurrentOrientation` reports which edge is up and `IsPortrait` accepts either portrait orientation. `WatchIdiom` delivers `B_MOBILE_ORIENTATION_CHANGED` on all four turns. `SetSupportedOrientations` limits the foreground window to its supported orientations. |
| Status bar | `SetStatusBarStyle(window, B_STATUS_BAR_DEFAULT / LIGHT / DARK)` while the window is in front; `SetFullScreen(window, true)` hides the status bar; a tap in the middle of the status bar scrolls the front window's `ScrollView` (with `SetScrollsToTop(true)`) to its top. `SetApplicationBadge(count or word)` draws a red badge on the application's icon on the home screen. |
| Accessibility | Segments, tabs, cards, their close buttons, action-sheet choices and table row editing buttons appear individually in the accessibility tree. The playback scrubber and sliders expose their range and increment/decrement actions. Glyph-only buttons have localized names. Use `MetalButton::SetAccessibleName()` for a more specific action. `BAccessible::Announce` speaks a line. |
| Localization | The kit's own words (Cancel, Back, Delete, ON and OFF, Copy...) are in libbe's catalog (`src/kits/interface/MobileKitStrings.cpp`). Table rows, their editing actions and section index, segments, browser cards and tabs, and sheet activities follow the language’s reading direction. Applications can override the sheet’s Cancel caption with `ActionSheet::SetCancelLabel()`. |

`tools/mobile-kit/check-vendored.sh` lists the copies of `MobileKit.h` that applications carry and their versions, and checks that every word of the kit is in the catalog list.

In gesture navigation, the shell sends B_MOBILE_NAVIGATE_BACK to the front window. A window prepared with PrepareWindow() invokes its visible Back button and returns whether it handled Back. At the root the shell minimizes the window and keeps its task card. Applications built with an older kit receive Escape.

## Preferences panels

The public `BMobileKit::Settings` namespace supplies the preferences UI. A
`SettingsPage` has a title bar and content. Use `FormPage` for grouped
switches, choices, sliders and text fields, or `ListPage` for a table.
`Navigator<Page>` keeps the root and detail pages attached while switching
between a phone stack and a tablet split. `FormNavigator` opens pages made by
callbacks, and `ModelNavigator` accepts keys identifying pages in a model.
`WindowPresentation` saves the desktop frame, limits, flags and default
button while the window shows its touch root. `TableRefill` preserves a
table's scroll position when its rows change. `AddMenuChoices`,
`InvokeMenuChoice`, `ColorPalette` and `SwatchBitmap` support choice and
colour rows.

The rows work the panel's desktop controls (or its settings code), so saving, Apply and Revert stay in one place; a panel rebuilds its pages after each change. Appearance, Backgrounds, Fingerprint, Notifications, Power and Screen are built this way.

## Try both presentations

Open a document on the desktop, note its frame, then start MobileShell or fold a convertible configured for air/OS Mobile. Select the running window from the switcher. Go home, launch a second supporting application and open the on-screen keyboard in a text field. Quit MobileShell or unfold the convertible. Both apps should show their desktop controls with their document or playback state intact. A desktop-only application should be absent from the launcher and have a labeled, closeable card in the task switcher.


A long press in a native text view selects a word. Drag either handle to
adjust the selection. In editable text, hold and move the finger to place
the caret under a 2× loupe. The shell checks the focused field before
offering Cut, Copy, Paste and Select all. An application can call
`ShowEditMenu(view, selectionRect, menu)` for a picture, a row or another
selection. The rectangle uses view coordinates. Enabled menu items send
their messages to the view, and the caller keeps ownership of the menu.


HID touchscreens report each complete contact frame with stable IDs.
Call `SetDirectTouch(view, true, true)` on an attached view to receive
`B_MOBILE_TOUCHES`. Parallel arrays carry `id`, `where` (screen coordinates),
`point` (view coordinates) and `contact phase` (began, changed or ended,
using the wheel phase constants). The first finger chooses the receiving
view for the sequence. A gesture filter recognizes pinch and rotation from
the same two IDs until either lifts. Under the shell, tapping with two
stationary fingers produces a secondary click.

Use `ScrollView::SetZoomLimits(min, max)` to enable pinch zoom. The default
zoom hook scales the content view's drawing. A subclass that lays out its
own document can override `Zoomed(scale, center)` and update its preferred
size. The scroll view keeps the content point under the moving midpoint.
MobilePlayground's Both ways page demonstrates this on its labeled grid.

## Terminals and other typing views (version 7)

A view that takes typing without being a `BTextView` gives the shell's keyboard its traits with the `SetKeyboardTraits(BView*, traits)` overload; the shell asks the focused view's window when the view gets the focus, as it does for a text view. `B_KEYBOARD_TERMINAL` asks for the keys a shell needs: the shell's Terminal layout, with a row of Esc, Tab, Ctrl, Alt, Home, End and arrows over US letters, and no corrections or capitals. The layout the user chose with the globe key comes back for the next field that is not a terminal. Terminal sets it on each of its views (`TermWindowMobile.cpp`).

Tracker's folder windows and Terminal are the reference adoptions of a large desktop window:

- **Tracker** (`src/kits/tracker/ContainerWindowMobile.cpp`) hides its menu bar, navigator, tabs, sidebar, details pane and status bar and puts a bar on top: Back with the parent folder's name, the folder's name, New folder, Select and More. A folder opens in place, a long press on an item opens its actions as a sheet, and Move to Trash shows a snackbar with Undo. In Select mode a bottom bar holds Trash, Duplicate, Get info and More. The icon grid has touch-sized icons (48 on a phone, 64 on a tablet), names that fit the cell, and is kept arranged. Places lists the sidebar's places and volumes; More holds New folder, Select and the settings with the window's menu commands below them.
- **Terminal** (`src/apps/terminal/TermWindowMobile.cpp`) puts a bar on top: the tab count (a sheet of tabs, New tab and Close tab), the title, a keyboard toggle, New tab and More (the menus as a sheet). On a tablet with more than one tab a row of tabs sits below the bar. The keyboard opens with the Terminal layout.

## Shared controls and feedback (version 6)

Use the [mobile design guide](MOBILE-DESIGN.md) for metrics, semantic colors, animation timing, accessibility and the visual test procedure. The [interaction demos](../../src/apps/playground/InteractionDemos.cpp) show message handling and ownership.

- Checkbox and RadioGroup send their value through BControl. Add options to a group before setting its zero-based selection. A removable Chip sends `remove` and leaves mutation to the owner. Delete and Backspace request removal.
- RangeSlider sends `lower` and `upper`. SetRange clamps the endpoints and prevents crossing. Space or Return switches handles. Home and End move the active handle to its limit.
- ExpansionPanel owns its body and changes visibility on activation. InlineBanner and EmptyState accept an optional action control. SkeletonView reserves rows without an animation timer.
- Pass a Tone when setting a badge. Use AddArchiveAction and AddFavouriteAction to label secondary row actions. SetDeleteMessage defines the trailing button. Only SetSwipeToDismiss(true) opts a reversible row into full-swipe dismissal. ClearSwipe closes the actions.
- ShowToast(owner, text, target, undo) displays a six-second Snackbar. Construct Snackbar directly for another label or duration. Include the affected record's stable identifier in the message. The app owns the operation and its expiry.
- Give BottomSheet an owner, title and content view, then call Open() or Open(true) to start expanded. The sheet owns and scrolls its content. By default it rests at 40% of the owner height. To keep an action visible above it, call SetCollapsedHeight() before Open() with the space below the action, including a margin. Use CollapsedHeight() to get the actual height and scroll the owner if necessary. The resting height normally stays between 30% and 50% and reserves room for the grip and a row when possible. A tap on the grip toggles heights. Drag down to dismiss, or use Back, Escape or Close.
- Add a ContextMenu as a view filter and give it actions before attachment. A hold, secondary click or Shift+F10 opens an ActionSheet. Actions carry the original item index where applicable. Resolve that index against the original data snapshot.
- Scroll retains the BScrollView return type and its range and proportion APIs. In a mobile presentation it uses the available width and shows temporary scroll indicators. The desktop keeps native scrollbars.

## Delayed search (version 8)

`SearchField` and `SearchBar` send edits immediately by default. For a
costly filter, call `SetModificationDelay(150000)` to wait 150 ms after
the last edit. `ModificationDelay()` returns the interval in microseconds.
The field still draws each edit. Use `FormPage::SetSearchable(placeholder, 150000)` for settings lists.
Time, Locale, Keymap, Shortcuts and **Input → Search** in MobilePlayground
use this delay. Searchable forms request the Search key on the shell keyboard.

Enter, the clear button, Escape with text, Cancel and a change of scope
act immediately. `SetText()` cancels pending delivery without sending a
message. Detachment also cancels it. Setting the delay to zero flushes a
pending edit and restores immediate delivery.

A vendored header can use this API when the SDK supplies
`<MessageDebouncer.h>`. Check `#ifdef B_MOBILE_KIT_DELAYED_SEARCH`
when supporting older SDKs. They retain immediate delivery. The launcher
resource stays at version 01. See [delayed search](DELAYED-SEARCH.md)
for the App Kit timer and the desktop equivalent.
