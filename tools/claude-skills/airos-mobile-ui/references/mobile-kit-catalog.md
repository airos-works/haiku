# Mobile Kit catalog

Everything is in namespace `BMobileKit` (header-only `MobileKit.h`). The "v"
column gives the `B_MOBILE_KIT_VERSION` that introduced the class or
function. A vendored copy older than that lacks it. Always check signatures
in the header the app compiles against: this table summarises the header on
master (v6).

## Structure and navigation

| Need | Mobile Kit | v | Desktop equivalent | Apple equivalent |
| --- | --- | --- | --- | --- |
| Switch between desktop and touch roots | `TouchPresentation(window, desktop, touch)` as the `PrepareWindow` functor | 5 | – | – |
| Drill-down stack with title and Back | `NavigationController(name, root)`, `NavigationPage(name, title)`; `Push`, `Back`, `PopTo`, `PopToRoot`, `SetPages`; page hooks `WillAppear`/`DidAppear`/…; `SetLeftItem`/`SetRightItem`, `SetHidesBackButton` | 5 | Card view or a new window | UINavigationController |
| Simple stack without a bar | `NavigationView::Push(page)`, `Back()` | 1 | `BCardLayout` | – |
| Peer sections with their own stacks | `TabbedView(name, message)`; `AddTab(page, label, glyph)`, `SetBadge`, `SetMaxVisibleTabs` (More) | 5 | `BTabView` or a sidebar | Tab bar |
| List beside detail | `SplitView(name, master, detail)`; `SetDetail`, `ShowDetail`, `SetMasterFraction`, `IsCollapsed` | 3 | `BSplitView` | Split view |
| Full-screen or form-sheet task | `ModalWindow(owner, page, B_MODAL_AUTOMATIC / FULL_SCREEN / FORM_SHEET)`, `Dismiss()` | 5 | Modal window or sheet | Modal sheet |
| Pages that swipe | `PagedView` + `PageControl` | 5 | – | Page view |
| Toolbars | `MetalBar(name, B_MOBILE_TOP_BAR / B_MOBILE_BOTTOM_BAR)`; `SetProgress(fraction)`; `TitleView(name, title)` | 2–3 | `BToolBar`, `BMenuBar` | Navigation bar, toolbar |
| Simple bar | `Bar` + `AddAction(name, label, message)` | 1 | – | Toolbar |
| Browser tabs | `TabBar(name, select, close)`; `AddTab(id, title, icon)`, `SetSelected` | 3 | Tab strip | Safari tab bar |
| Open-document cards | `CardGrid(name, open, close)`; `"id"`, `"index"` | 3 | – | Tab overview |
| Scroll container | `Scroll(name, content)` (returns a `BScrollView`) or `ScrollView(name, content)` (kinetic, pull to refresh, zoom, scroll to top) | 1, 5 | `BScrollView` | UIScrollView |
| Content frame | `WoodFrame(name, content)`, `SetRails(false)` | 2 | – | – |

## Controls

| Need | Mobile Kit | v | Desktop | Apple |
| --- | --- | --- | --- | --- |
| Bar or toolbar button | `MetalButton(name, label, message, B_ROUNDED_BUTTON / B_PILL_BUTTON / B_BACK_BUTTON / B_PLAIN_BUTTON, glyph)`; `SetProminent`, `SetBadge`, `SetGlyphText`, `SetHighlighted`, `SetAccessibleName`, `SetIcon` | 2–5 | `BButton` | Bar button |
| Native button sized for touch | `Action(name, label, message)` or `TouchTarget(control)` | 1 | `BButton` | Button |
| Menu of choices from a button | `MenuButton(name, label, message)`; `AddItem`, `SetShowsSelection`, `SetSelected` | 5 | `BMenuField` | Pop-up or pull-down button |
| Immediate on/off | `Switch(name, message, on)`; `SetLabels` | 5 | `BCheckBox` | Switch |
| Independent options | `Checkbox(name, label, message)` | 6 | `BCheckBox` | Checkbox, list check |
| One of a few | `RadioGroup(name, message)`; `AddOption`, then set a zero-based value | 6 | `BRadioButton`s | Segmented control or list check |
| Segments or transport | `SegmentedControl(name, message, momentary)`; `AddSegment(label, glyph, message)`, `Select`, `"index"` | 2 | Radio row | Segmented control |
| Filter tokens | `Chip(name, label, message, removable)`; `remove=true` on ✕, Delete or Backspace | 6 | – | Token |
| Approximate value | `TouchSlider`; `MetalSlider` (volume, 0–1000); `Slider(name, label, message, …)` | 1–5 | `BSlider` | Slider |
| Range | `RangeSlider(name, message, min, max)`; `"lower"`, `"upper"`; Space switches handles | 6 | Two sliders | – |
| Small count | `Stepper(name, message, min, max, value)`; `SetStep`, `SetWraps` | 5 | `BSpinner` | Stepper |
| Wheels, dates | `PickerView`, `DatePicker` (date, time, date and time; minute interval), `MonthView` (event dots) | 5 | `BMenuField`, calendar | Picker |
| Single-line text | `TextInput(name, placeholder, message, modification)`; `SetGlyph`, `SetBorder`, `SetSecure`, `SetKeyboardTraits`, clear button | 5 | `BTextControl` | Text field |
| Native field sized for touch | `TextField(name, label, text, message)` | 1 | `BTextControl` | – |
| Multi-line text | `TextArea`; `SetLines(min, max)` | 5 | `BTextView` | Text view |
| Search | `SearchBar(name, placeholder, modified, search, cancel)`; `SetScopes`; `"text"`, `"scope"`. `SearchField` (v2) inside a bar | 2, 5 | Filter field | Search bar |
| Disclosure | `ExpansionPanel(title, content, expanded)` | 6 | Disclosure | Disclosure group |
| Forms | `FormView`; `AddSection`, `AddSwitch`, `AddTextField`, `AddSlider`, `AddChoice`, `AddValue`, `AddButton`, `AddNote`, `SetTarget` | 5 | Grid of labelled controls | Grouped form |

## Lists and grids

| Need | Mobile Kit | v |
| --- | --- | --- |
| Rows | `TableView` (a `BListView`; put it in `Scroll()`) of `TableRow(title, detail, message)` | 3 |
| Row content | `SetIcon` (copied), `SetGlyph`, `SetStyle(B_ROW_SUBTITLE / B_ROW_VALUE / B_ROW_LABEL_VALUE)`, `SetBadge(text, tone)`, `SetWrapsText` | 3–5 |
| Accessories | `SetAccessory(B_ROW_CHEVRON / B_ROW_CHECK / B_ROW_SWITCH)`; `SetSwitch(on)`; `SetDetailMessage` (info button) | 3–5 |
| Sections | `SetHeader(true)`, `SetFooter(true)`, `TableView::SetGrouped(true)`, `SetShowsIndex(true)` | 3–5 |
| Editing | `SetEditing`; `SetDeleteMessage` (minus, then Delete); `SetInsertMessage`; `SetReorderMessage` (`"from"`, `"to"`); `SetMultipleSelectionEditing` + `CheckedRows()` | 3–5 |
| Swipe actions | `AddSwipeAction(label, message, …)`, `AddArchiveAction`, `AddFavouriteAction`; `SetSwipeToDismiss(true)` only for reversible rows; `ClearSwipe` | 5–6 |
| Empty table | `SetEmptyText(text)`, or an `EmptyState` in its place | 3, 6 |
| Destructive row | `SetDestructive(true)` (centered red title) | 3 |
| Tiles | `GridView` (sections, badges, selection mode) | 5 |
| Keep scroll position when refilling | `Settings::TableRefill` | 5 |

A tap sends the row's message with `"index"` to the table's target (or the
window). Resolve `"index"` against the data snapshot that was shown, not
against a model that has since changed.

## Transient surfaces and feedback

| Need | Mobile Kit | v | Messages |
| --- | --- | --- | --- |
| Choices after an action, share look | `ActionSheet(owner, title)`; `AddAction(label, msg, B_ACTION_DESTRUCTIVE)`, `AddCheckedAction`, `AddActivity(label, glyph, msg)`, `SetCancelLabel`; `Open()` or `OpenFrom(view)` | 1–5 | The original message to the owner or target |
| Alert | `Alert(owner, title, message, B_ALERT_PLAIN / TEXT_INPUT / SECURE_INPUT / LOGIN)`; `AddButton(label, msg, style, preferred)`, `SetTarget`, `Go()`. `ShowAlert(owner, title, message)` | 5 | `"which"`, each field's `"text"`, or `B_MOBILE_ALERT_DONE` |
| Popover (tablet) | `Popover(owner, content)`; `SetContentSize`, `SetDismissMessage`, `OpenFrom(view)`, `Dismiss()` | 5 | dismiss message |
| Bottom drawer | `BottomSheet(owner, title, content)`; `SetCollapsedHeight`, `Open(expanded)`, `SetExpanded` | 6 | |
| Context actions | `ContextMenu(title, target)` as a view filter; `AddAction` before attachment | 6 | `"index"` of the item |
| Edit menu over a selection | `ShowEditMenu(view, rect, menu)`, `AddEditMenuItem(textView, label, msg)` | 5 | |
| Confirmation | `ShowToast(window, text, glyph)` | 3 | |
| Undo after a change | `ShowToast(owner, text, target, undo)` / `Snackbar(owner, text, target, action…)` with `Go(duration)` | 6 | The undo message |
| Persistent problem | `InlineBanner(text, tone, action)` | 6 | |
| No results | `EmptyState(glyph, title, explanation, action)` | 6 | |
| Placeholder while loading | `SkeletonView(rows)` | 6 | |
| Spinner, progress, HUD | `ActivityIndicator`, `ProgressView`, `ShowHUD(owner, text)` | 5 | |
| Shell activity spinner | `BeginNetworkActivity()` / `EndNetworkActivity()` | 5 | |
| Share | `ShareSheet(owner)`; `SetText`, `SetURL`, `AddFile` | 5 | `B_MOBILE_SHARED` |
| Pick pictures, camera | `ImagePicker(target, message, multiple)`; `ShowCamera()` | 5 | `refs` |

## Window, device and shell

| Function | v | Purpose |
| --- | --- | --- |
| `PrepareWindow(window, change, systemPanel)` | 1 | Register with the shell and call `change(true)` if one is running. Call before the first `Show()` |
| `B_MOBILE_VIEW_CHANGED` (`"mobile"` bool) | 1 | Switch presentation, which can repeat |
| `WatchIdiom(window)`, `WindowIdiom`, `IsPhone`, `IsCompactWidth(width)` | 5 | Idiom; `B_MOBILE_IDIOM_CHANGED` |
| `CurrentOrientation`, `IsPortrait`, `SetSupportedOrientations` | 5 | `B_MOBILE_ORIENTATION_CHANGED` |
| `SetKeyboardTraits`, `AddKeyboardAccessory`, `ShowKeyboard`, `HideKeyboard` | 5 | `B_MOBILE_KEYBOARD_CHANGED` (keyboard frame) |
| `SetKeyboardTraits(BView*, traits)` for a typing view that is not a `BTextView`; `B_KEYBOARD_TERMINAL` (Esc, Tab, Ctrl, Alt and arrow row) | 7 | Terminal's `TermView` |
| `SetDirectTouch(view, true)` / `(view, rect)` / `(view, true, true)` | 4 | A finger is a mouse on this view. With multiple contacts, `B_MOBILE_TOUCHES` |
| `GestureFilter(flags, target)`, `AddGesture(view, flags, msg, target)` | 5 | `B_MOBILE_GESTURE` with `"gesture"`, `"state"`, `"where"` |
| `SetStatusBarStyle`, `SetFullScreen`, `SetApplicationBadge` | 5 | Shell chrome |
| `B_MOBILE_NAVIGATE_BACK` | 5 | Shell Back gesture. A prepared window invokes its visible Back |
| `B_MOBILE_WINDOW_QUERY` reply `"primary"` | 1 | Full-screen floating windows identifying as primary |
| `SetTint`, `SetWindowSkin(B_GRAPHITE_SKIN / B_ALUMINIUM_SKIN / B_PANEL_SKIN)`, `CurrentSkin`, `IsDarkSkin` | 2–3 | Look |
| `TargetSize`, `ControlHeight`, `Metrics::*`, `Motion::*`, `ReduceMotion`, `ToneColor` | 1–6 | Measurements |
| `DrawGlyph(view, glyph, rect, color)`, `Icon`, glyph names `B_GLYPH_*` | 2–5 | Material Design Icons 7.4.47 outlines. Browse them in MobilePlayground's Controls → Glyphs. More from the same family, as HVIF for `Icon::SetVector()`: the airos-icons skill |
| `DeclareSupport(resources)`, `SupportsMobileView(ref)` | 1 | `MOBV` resource |

## Preferences panels (`BMobileKit::Settings`)

- `SettingsPage`, with `FormPage` (grouped controls) and `ListPage`
  (tables).
- `Navigator<Page>`, `FormNavigator` and `ModelNavigator` give a phone
  stack or a tablet split, keeping the root attached.
- `WindowPresentation` / `ModelWindowPresentation` save the desktop frame,
  limits, flags and default button while the touch root shows.
  `NeedsRebuild()` reports a crossing of the phone/tablet width.
- `ControlMirror` turns a desktop view's check boxes, radios, menu fields,
  lists and buttons into rows that operate those same controls. Saving,
  Revert and Defaults stay in the desktop code.
- `ScrollPane` / `Scrolled()` scroll a view of any size without passing its
  minimum size up to the window.
- `AddMenuChoices`, `InvokeMenuChoice`, `ColorPalette`, `SwatchBitmap`.

Reference implementations: the Appearance, Backgrounds, Notifications, Power
and Screen preferences, and the seven panels in
`docs/airos/MOBILE-PREFERENCES-PANELS.md`. Apps: Summit (browser, v3
reference), airTime, Weather, aircal, AirTop, airShot.
