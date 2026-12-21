# Touch design for air/OS Mobile

This file adapts Apple's iOS and iPadOS HIG to Mobile Kit, paraphrased, with
the measurements from `docs/airos/MOBILE-DESIGN.md`. Mobile Kit's own drawing
(skins, bars, glyphs) defines the look. This file covers behavior and
structure.

## Idiom and layout

| Idiom | When | Structure |
| --- | --- | --- |
| Phone (`B_IDIOM_PHONE`) | Window narrower than 18 touch targets (`IsCompactWidth`, 810 layout units at 12 pt). A small tablet with large text counts as a phone | One column. A navigation stack with drill-down and Back. Frequent actions in a bottom bar. Sheets slide from the bottom |
| Tablet (`B_IDIOM_TABLET`) | Wider | A list beside its detail (`SplitView`, list about 36 % of the width, at least seven targets wide). Popovers anchored to their control. Toolbars at the top |
| Desktop (`B_IDIOM_DESKTOP`) | No shell | The desktop layout. A desktop window of the same width keeps desktop controls |

- Design for the **size**, not the device. Watch `B_MOBILE_IDIOM_CHANGED`
  (from `WatchIdiom`) and `B_MOBILE_ORIENTATION_CHANGED`. Rotation, the
  keyboard opening and work-area changes all resize the window.
- Keep the same features in both idioms. The tablet shows more at once; it
  doesn't add functions the phone lacks.
- The window fills the work area between the shell's status bar and its
  bottom bar or keyboard. Content scrolls between the app's own bars. Don't
  put critical controls where the keyboard will cover them.
- Leave the screen edges to the shell's gestures: side-edge swipe is Back,
  the bottom bar shows cards, and the status bar pulls down the action drawer.
  Don't put drag handles or custom swipes within a finger's width of those
  edges.

## Navigation

- **Hierarchical:** `NavigationController` with `NavigationPage`s, for
  drilling from a list into its detail. The title sits in the top bar,
  `SetLeftItem` and `SetRightItem` take one or two actions, and the Back
  button carries the previous page's title. Back, Escape and the shell's
  Back gesture (`B_MOBILE_NAVIGATE_BACK`) all pop the same stack. At the
  root, Back minimizes the app to its card.
- **Flat:** `TabbedView` for 2–5 peer top-level areas, each with its own
  stack. Tapping the lit tab again pops it to the root. Tabs past the limit
  gather into More. Never use tabs for actions, and don't disable or hide a
  tab: explain an empty one inside it.
- **Content-driven:** `PagedView` + `PageControl` for a few peer pages
  (onboarding, photos), a `CardGrid` for open documents or tabs, and
  `GridView` for tiles.
- **Tablet:** `SplitView` keeps the list visible and highlights the shown
  row. On a phone the same `SplitView` collapses (`ShowDetail(true/false)`).
  `Settings::Navigator` / `FormNavigator` handle the phone-stack versus
  tablet-split switch for settings.
- Preserve per-tab stacks, scroll positions, selections and drafts across
  presentation changes, rotation and app switches. Restore them by stable ID,
  never by row index.

## Modality and transient UI

Use the least interrupting surface that works:

| Situation | Use | Notes |
| --- | --- | --- |
| Choices that follow an action the person just started (share, delete options, sort) | `ActionSheet` (`Open()` on a phone, `OpenFrom(view)` beside the anchor on a tablet) | Cancel sits apart, and destructive items are red (`B_ACTION_DESTRUCTIVE`). Keep it to about four choices. `AddCheckedAction` marks the current choice |
| Critical information, or a decision that blocks progress | `Alert` (`AddButton`, up to two text fields) or `ShowAlert` | Rare. Name the result in the buttons. Never at launch, and never two at once |
| A short related task (compose, add an item, filter) | `ModalWindow` with a `NavigationController`, Cancel leading and Done trailing | If there are unsaved changes, confirm before dismissing with an action sheet (discard, save, keep editing) |
| Supplementary content beside the main task (details, options, a player queue) | `BottomSheet` (resting at about 40 % of the height, expandable) | Non-modal. Dragging down, Back, Escape or Close dismisses it. Use `SetCollapsedHeight()` to keep an action visible above it |
| A small option set anchored to a control (tablet) | `Popover` with `OpenFrom(view)` | On a phone use a sheet or a pushed page instead. A tap outside dismisses it. One at a time |
| Choosing from a list inside a form | `MenuButton` (opens an action sheet) or a pushed page of check-marked rows | |
| Secondary actions on an item | `ContextMenu` filter (long press, secondary click, Shift+F10) | Each command must also be visible somewhere else |

- Don't stack modal surfaces. Close one before showing another. A dialog
  that a sheet opens is the exception.
- Keep transient UI owned through a `BMessenger`, and dismiss it when the
  presentation changes, before the desktop layout comes back.

## Controls and targets

- **Target size:** `TargetSize()`, which is 3.75 × the plain font size (45 at
  12 pt). It is the minimum hit area and the minimum row height. Visible
  artwork can be smaller (`ControlHeight()`, `Metrics::GlyphSize()`), but
  center it in the full target. Keep adjacent targets distinct. A removable
  chip's ✕ gets its own target.
- **Spacing:**
  - `Metrics::Space()` (half the font size) between related elements;
  - `Space(2)` for content insets;
  - `Space(3)` between sections;
  - `Metrics::Hairline()` for dividers.
- **Corners:** small for check boxes and small insets, medium for buttons
  and segmented controls, large for cards, and pill for capsules. No
  radius exceeds half the shorter side.
- **Type:** `Metrics::Font(Title / Section / Body / Caption)`, where Title
  is bold at 1.2 × body and Caption is 0.9 × body. The line height is the
  rounded-up sum of ascent, descent and leading. Measure translated text,
  wrap explanations, and truncate a secondary label only when the full value
  is available elsewhere.
- **Buttons:** one prominent primary action per screen
  (`MetalButton::SetProminent`), labelled with a verb. Icon-only buttons need
  an accessible name. While waiting, show progress in place and change the
  label ("Sending…").
- **Icons:** `B_GLYPH_*` from the kit, else a symbol from the airos-icons catalog
  (the same family). One symbol means one thing on the desktop and on touch. Tab
  bar items and activities always have a label below the symbol. In a bar use a
  symbol alone only for actions everybody knows: Back, Search, Add, Share, More.
- **Choice controls:**
  - `Switch` for a setting that applies immediately;
  - `Checkbox` for independent options in a list or form;
  - `RadioGroup` or `SegmentedControl` for 2–5 exclusive options;
  - `MenuButton` or a pushed list for more;
  - `Chip` for filters;
  - `RangeSlider` for intervals, `Stepper` for small counts, `TouchSlider`
    for approximate values;
  - `PickerView` or `DatePicker` for wheels.
- **Lists:** `TableView` with `TableRow`.
  - A chevron accessory means the row drills down. A check means a choice.
    A switch row toggles.
  - The detail button opens information without navigating.
  - Destructive rows are centered and red.
  - Sections use headers and footers, and `SetGrouped(true)` gives rounded
    cards.
  - `SetShowsIndex` adds an index for long alphabetical lists.
  - Editing mode gives delete, insert, reorder and multiple selection.
- **Forms:** `FormView` with `AddSection(title, footer)` and rows
  (`AddSwitch`, `AddTextField`, `AddChoice`, `AddValue`, `AddButton`,
  `AddNote`). Validate when a field commits and show the error under it.

## Gestures

| Gesture | Meaning |
| --- | --- |
| Tap | Activate or select. Moving outside the target cancels |
| Long press | Context menu (`ContextMenu`), or text selection in text |
| Drag or flick | Scroll (the shell turns finger drags into pixel wheel events), move a knob, reorder by the grip |
| Swipe on a row | Reveal row actions (`AddSwipeAction`, Delete). A full trailing swipe past 55 % may dismiss, if the row opted in |
| Pull down at the top | Refresh (`ScrollView::SetRefreshMessage`) |
| Pinch | Zoom (`ScrollView::SetZoomLimits`) |
| Two-finger tap | Secondary click |
| Edge swipe | **The shell's Back.** Don't use it in the app |

- Prefer the standard gestures. A custom gesture (`GestureFilter`) must be
  discoverable, must not collide with scrolling, and needs a visible
  alternative.
- Use `SetDirectTouch` only on true drawing or drag surfaces (canvas, map
  pan tool). Elsewhere the finger must scroll and select. Avoid two scroll
  owners on one axis.
- Give the press state immediately on touch down, act on release, and cancel
  if the finger leaves.

## Keyboard (on screen)

- Set traits on each field with
  `SetKeyboardTraits(textView, KeyboardTraits)`:
  - type: email, URL, number pad, decimal pad, phone pad;
  - return key: Go, Search, Send, Done, Next, Join;
  - capitalization;
  - autocorrect off for names, codes and URLs;
  - `secure` for passwords.
- In multi-field forms, add Previous, Next and Done with
  `AddKeyboardAccessory`. Return on the last field submits, or moves on when
  the return key is Next.
- The keyboard shrinks the window (`B_MOBILE_KEYBOARD_CHANGED`). Scroll the
  focused field into view and keep the primary action reachable.
- Don't open the keyboard unasked on a screen people come to read. Do focus
  the field on a screen whose only purpose is input (search, compose).
- Selection and the edit menu come from the shell. Add app items with
  `AddEditMenuItem`, and use `ShowEditMenu` for non-text selections.

## Search

`SearchBar(name, placeholder, modified, search, cancel)` at the top of the
list it filters:
- filter as the person types (`"text"`);
- scope with `SetScopes` (`"scope"`), defaulting to the broadest;
- Cancel clears and dismisses the keyboard;
- show recent or suggested searches before typing;
- show `EmptyState` when nothing matches, with what was searched and what to
  try.

## Feedback and status

| State | Use |
| --- | --- |
| Waiting for content | `SkeletonView` rows in the content's place. `ActivityIndicator` for small areas. Never a blank screen |
| Determinate progress | `ProgressView`. `MetalBar::SetProgress` for page loads. `ShowHUD` for short modal work |
| Network activity | `BeginNetworkActivity()` / `EndNetworkActivity()` (shell status bar spinner, counted) |
| Query succeeded, no results | `EmptyState(glyph, title, explanation, action)` |
| Problem the person must read or act on | `InlineBanner(text, tone, action)`, persistent, near the content |
| Brief confirmation | `ShowToast(window, text, glyph)` |
| A reversible change | `ShowToast(owner, text, target, undoMessage)`: a six-second Snackbar with Undo. Include the record's stable ID in the message |
| Count or status on an item | `SetBadge(text, tone)`. Use badges sparingly, for things needing attention |
| App-level attention | `SetApplicationBadge(count or word)` on the home screen icon |

Tones (`B_TONE_NEUTRAL`, `_INFO`, `_SUCCESS`, `_WARNING`, `_ERROR`) always
come with a word, a symbol or a count, and keep one meaning throughout the
app.

## Motion

- Use `Motion::Toggle` (150 ms) for switches, `Motion::Settle` (200 ms) for
  pickers and drawers settling, and `Motion::Transition` (240 ms) for
  navigation, pages and overlays. Use a cubic ease-out on elapsed time.
- Follow the finger directly during a drag. Add resistance past a scroll
  boundary, and stop momentum at the edge.
- Read `ReduceMotion()` at the start of a transition, not on each frame.
  When it is on, jump straight to the final state. Direct manipulation,
  pull to refresh, timeouts and Undo keep working.
- Motion explains a change of place or state. It is never decoration, never
  the only signal, and never repeats on its own.

## Color and skin

- Kit views draw from the current skin (`CurrentSkin()`, graphite or
  aluminium follows the panel color, `SetWindowSkin` per window). Custom
  views use the skin's colors or system UI colors in background and text
  pairs, and repaint on `B_COLORS_UPDATED`.
- Pick one app accent (`SetTint(window, color)`). Check light and dark text
  against both ends of its gradient. `B_TRANSPARENT_COLOR` restores the
  default.
- Contrast: 4.5:1 for text and 3:1 for meaningful outlines. Test both skins
  and high contrast.

## Writing

- "Tap", not "click". Use short sentence-case labels and verb buttons.
  Titles are nouns.
- Empty states and errors say what happened and the next step: "No saved
  places. Tap + to add one."
- Avoid "we" and blame. Possessives sparingly: "Favorites", not "Your
  favorites".
