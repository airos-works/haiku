# Layout, text, icons, color and scaling

## Layout API

Build every window with the Layout API. The layout then follows the font
size, the translation and the display scale without code changes.

```cpp
BLayoutBuilder::Group<>(this, B_VERTICAL, 0)        // window root: no gaps
	.Add(fMenuBar)
	.AddGroup(B_VERTICAL, B_USE_DEFAULT_SPACING)
		.SetInsets(B_USE_WINDOW_SPACING)             // outer margin
		.AddGrid(B_USE_DEFAULT_SPACING, B_USE_SMALL_SPACING)
			.Add(fNameControl->CreateLabelLayoutItem(), 0, 0)
			.Add(fNameControl->CreateTextViewLayoutItem(), 1, 0)
			.Add(fKindField->CreateLabelLayoutItem(), 0, 1)
			.Add(fKindField->CreateMenuBarLayoutItem(), 1, 1)
		.End()
		.Add(fScrollView, 1.0f)                       // weight: takes spare space
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(fCancelButton)
			.Add(fOKButton)
		.End()
	.End();
```

- **Spacing constants** (`InterfaceDefs.h`, resolved by
  `BControlLook::ComposeSpacing`, which scales with the font):
  - `B_USE_WINDOW_SPACING`: outer insets.
  - `B_USE_DEFAULT_SPACING` / `B_USE_ITEM_SPACING`: between related items.
  - `B_USE_HALF_ITEM_SPACING` and `B_USE_SMALL_SPACING`: tight groups.
  - `B_USE_BIG_SPACING`: between sections.
  - `B_USE_BORDER_SPACING`: inside framed areas.
  - The window root group usually has spacing 0, so the menu bar and
    toolbar touch the edges, with an inner group carrying the insets.
- **Alignment:** put labels and fields in a grid so the fields share a
  leading edge, and align the labels to the trailing edge of their column
  (the `Create…LayoutItem` pairs do this). Keep related values on shared
  baselines.
- **Weights and glue:** give spare space to the content that benefits from it
  (a list, a document, a plot). Use glue to push buttons to the trailing
  edge. A glue item in a toolbar can starve a label beside it: give the
  status or host label the weight instead.
- **Explicit sizes** are a last resort:
  - `SetExplicitMinSize`, `SetExplicitMaxSize`, `SetExplicitPreferredSize`
    take `BSize`; `B_SIZE_UNSET` and `B_SIZE_UNLIMITED` are the special
    values.
  - `SetExplicitAlignment(BAlignment(B_ALIGN_LEFT, B_ALIGN_TOP))` for a
    control that shouldn't stretch.
  - `B_ALIGN_USE_FULL_WIDTH` lets a control fill.
- **Card and split layouts:**
  - `BCardLayout` / `BCardView` switch between loading, empty, error and
    content states in one place.
  - `BLayoutBuilder::Split<>` for resizable panes. Set a minimum size on
    each pane and `BSplitView::SetCollapsible(index, …)`, and save the
    divider positions (restore them with `SetItemWeight`).
- **Hidden views:** a hidden view's layout item can still take space with
  glue around it. Add optional rows only when they are used, or put them in
  a card.

### Layout traps (seen in this fork's apps)

- **The smallest maximum wins across a group.** In the direction across a
  group (width in a vertical group, height in a horizontal one), the
  group's maximum is the *smallest* maximum of its children
  (`OneElementLayouter`). Some views report their preferred size as their
  maximum:
  - `BStringView`, `BCheckBox` and `BRadioButton` (both ways);
  - a `BButton`'s width;
  - every `BTextControl` and `BMenuField` height.

  One of them alone in a column caps the column. Under
  `B_AUTO_UPDATE_SIZE_LIMITS` it caps the *whole window*, which then opens
  at that size and can't be widened. Two cases from this fork: Natter opened
  370 px wide; a check box under a list made a test window 122 px wide.

  Fixes:
  - wrap such a control in a horizontal group with glue
    (`.AddGroup(B_HORIZONTAL).Add(checkBox).AddGlue().End()`);
  - give it `SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET))`
    plus a left alignment;
  - for body text that should fill the space, use a read-only `BTextView`
    (next item).
- **Read-only `BTextView` floats in the middle.** A non-editable text view
  reports height-for-width (`HasHeightForWidth()`). `BLayoutItem::AlignInFrame`
  then caps its height at the height of its text. A view's default vertical
  alignment is center, so the text sits halfway down a tall cell. Pin it:
  `textView->SetExplicitAlignment(BAlignment(B_ALIGN_USE_FULL_WIDTH,
  B_ALIGN_TOP))`. The same height-for-width makes the window's minimum
  height grow with the text. If the text can be long, wrap the view in a
  `BScrollView` instead: the scroll view has no height-for-width, so it
  fills its cell and scrolls.
- **Fractional `StringWidth()`.** It can exceed the final rounded
  `Bounds().Width()`, which turns the label into an ellipsis. Round the
  required widths up (`ceilf`), and give expanding labels unlimited
  maximum width.
- **A `BView` without a layout reports its current size as `MinSize()`.**
  Custom views in split views and groups must set explicit minimum and
  preferred sizes, or panes never shrink and showing a pane pushes the
  window off screen.
- **A view with its own layout** is added to the parent's layout as that
  `BLayout`, so overriding the view's `MinSize()` does nothing. Set the
  sizes on the layout, or subclass the layout.
- **Weight 0 means only the minimum width** to the Haiku layouter.
- **Shrinking:** after you grow a window (or return from the mobile
  presentation), check that it can shrink again. Size limits computed from
  a large state can stick.

## Text and fonts

- Use `be_plain_font` for everything, `be_bold_font` for headings and
  emphasis, and `be_fixed_font` for code and terminal-like content. Don't
  pick font families or absolute point sizes. For a heading, scale from the
  plain size (`font.SetSize(ceilf(be_plain_font->Size() * 1.2f))`). Limit a
  window to two or three sizes.
- Line height is `ceilf(ascent + descent + leading)` from `GetFontHeight()`.
  Place baselines with it.
- Measure the **translated, real** strings: the longest day name, the widest
  number, the units, a bold heading, a host name. Set minimum sizes from
  those measurements, rounded up.
- Truncate only a secondary label, and only if its full value is still
  available (a tooltip, or a detail view). Use `B_TRUNCATE_MIDDLE` for paths
  and file names and `B_TRUNCATE_END` for prose. Wrap explanations in a
  read-only `BTextView`, never in a single long `BStringView`.

### Wording

- **Sentence case** everywhere: "Open recent", "Show hidden files", "Save as…".
- **Ellipsis:** use `B_UTF8_ELLIPSIS` ("…"), never "...", and only when the
  command needs more input before acting.
- Commands and buttons are verbs, settings are nouns or "Verb noun"
  phrases, and menu titles are single nouns.
- Labels end with a colon in a form (`BTextControl` labels: "Name:"). Check
  box and radio labels have no colon.
- Use no abbreviations or acronyms the audience wouldn't use. Use numerals
  for numbers, and show units ("12 MiB", "3 min").
- Error and empty-state text: say what happened, then what to do. "Couldn't
  connect to mail.example.com. Check the server name in Settings." Don't
  blame the user or use "Oops". Raw error codes go into a "Details"
  disclosure or the log.

### Localization

- At the top of each source file:
  `#undef B_TRANSLATION_CONTEXT` then
  `#define B_TRANSLATION_CONTEXT "MainWindow"`, plus `#include <Catalog.h>`.
- `B_TRANSLATE("Save")`, and `B_TRANSLATE_COMMENT("Open", "verb, menu")`
  when a string is ambiguous. `B_TRANSLATE_SYSTEM_NAME("MyApp")` for the app
  name. `B_TRANSLATE_MARK` for static tables, translated later with
  `B_TRANSLATE_NOCOLLECT`.
- Use placeholders, not concatenation:
  `BString text(B_TRANSLATE("Delete \"%name%\"?")); text.ReplaceFirst("%name%", name);`.
  Use `BStringFormat` for plurals
  (`"{0, plural, one{# file} other{# files}}"`).
- Format numbers, dates, sizes and durations with `BNumberFormat`,
  `BDateFormat`, `BDurationFormat` and `string_for_size()` (private
  `StringForSize.h`, libshared.a).
- German and Finnish run 30–40 % longer: lay out for that.
- Link `-llocalestub` (makefile-engine: `LOCALES`, `make catkeys`).

## Icons

Make and check them with the **airos-icons** skill (`airicon.py`): it has the
catalog of symbols, the previews at every scale and the code to show them.

- **Program and document icons** are HVIF vectors, stored in the rdef as
  `resource vector_icon`. They show one object with volume, seen from slightly
  above, with a dark outline. Supply document icons for the app's own file types.
- **Interface symbols** (menus, buttons, tool bars, rows): simple and flat, one
  color, one family, size and weight per window. Sizes are multiples of 4 units
  (16, 24, 28 …), which are whole pixels at 125, 150 and 175 %.
  `BControlLook::ComposeIconSize()` can return others with a larger font: round
  them, as `VectorIcons::Size()` does.
- **Keep the vector.** A bitmap filled by `BIconUtils::GetVectorIcon()` is drawn
  again as a vector at the display's scale. Tinting its pixels, or drawing the
  glyph with `BView` calls into a `B_BITMAP_ACCEPTS_VIEWS` bitmap, ends that and
  blurs it. Recolor the icon's data with `VectorIcons::CreateSymbol()`.
- Use system icons where they exist (`BMimeType::GetIcon`, `BNodeInfo` for
  file icons). Icons need a text equivalent: a tooltip and an accessible
  name.

## Color

Use the semantic roles in `color_which` (`InterfaceDefs.h`), **paired** with
their text role:

| Surface | Background | Text |
| --- | --- | --- |
| Window or panel | `B_PANEL_BACKGROUND_COLOR` | `B_PANEL_TEXT_COLOR` |
| Document or content | `B_DOCUMENT_BACKGROUND_COLOR` | `B_DOCUMENT_TEXT_COLOR` |
| Control face | `B_CONTROL_BACKGROUND_COLOR` | `B_CONTROL_TEXT_COLOR` |
| List | `B_LIST_BACKGROUND_COLOR` | `B_LIST_ITEM_TEXT_COLOR` |
| List selection | `B_LIST_SELECTED_BACKGROUND_COLOR` | `B_LIST_SELECTED_ITEM_TEXT_COLOR` |
| Menu | `B_MENU_BACKGROUND_COLOR` (+ `_SELECTED_`) | `B_MENU_ITEM_TEXT_COLOR` (+ `_SELECTED_`) |
| Tooltip | `B_TOOL_TIP_BACKGROUND_COLOR` | `B_TOOL_TIP_TEXT_COLOR` |
| Links | – | `B_LINK_TEXT_COLOR`, `_HOVER_`, `_VISITED_`, `_ACTIVE_` |
| Status | – | `B_SUCCESS_COLOR`, `B_FAILURE_COLOR` |
| Accent or focus | `B_CONTROL_HIGHLIGHT_COLOR`, `B_CONTROL_MARK_COLOR`, `keyboard_navigation_color()` | |

- In views, use `SetViewUIColor(role)`, `SetLowUIColor(role)` and
  `SetHighUIColor(role, tint)`. With them, appearance changes repaint
  automatically. For darker or lighter shades use tints (`B_DARKEN_1_TINT`,
  `B_LIGHTEN_1_TINT`, `B_DISABLED_LABEL_TINT`), never fixed RGB values.
- **Dark mode** (air/OS): `ui_dark_mode()` tells the current state. On
  `B_COLORS_UPDATED` (it carries `be:previous colors`), recompute colors you
  cached, rebuild cached bitmaps and gradients, and forward the message to
  the base class. Apps that copy colors at attach time don't follow a live
  switch: test the switch with the window open (Screen preferences, or
  `screenmode --dark-mode on`, then `off`).
- **Contrast:** 4.5:1 for body text and 3:1 for large text and meaningful
  outlines, in both light and dark. In tinted overlays, check text against
  the actual blended color.
- **Meaning:** never rely on color alone. Use red plus an icon plus words for
  errors, and series colors plus names or markers in charts. Keep one color
  per meaning across the app. Reserve the accent for selection, focus and
  the one primary action.

## Scaling (HiDPI)

- Layout coordinates are **logical**. app_server renders at the display's
  device scale (`BScreen(window).DeviceScale()`: 1.0, 1.25 … 2.5).
  Separately, the user's font size scales everything built from font
  metrics. A layout built as above needs no code for either.
- Drawing lines and frames: draw one logical pixel and let app_server snap
  it. `BControlLook` already groups frame lines so they look even at
  125/150/175 %. Don't fake hairlines with half-pixel offsets.
- Bitmaps you render yourself (thumbnails, plots, cached drawing):
  - Either render at logical size and draw with `B_FILTER_BITMAP_BILINEAR`
    (soft),
  - or render at `DeviceScale()` times the size into a bitmap created with
    `B_DEVICE_PIXEL_BITMAP`, drawn one to one, which is crisp.
  - Re-render on `B_SCREEN_CHANGED` (its `"device scale"` field).
- See `docs/airos/SCALING.md` and `FULL-DENSITY.md`. Check every new window
  at 100, 150 and 200 % (`screenmode --display 1 --scale 150`. List the
  displays with `screenmode -d`, and give one `--display`/`--scale` pair
  per call).
