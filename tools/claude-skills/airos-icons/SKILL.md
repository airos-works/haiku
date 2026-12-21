---
name: airos-icons
description: Design, make, check and integrate icons for native air/OS (Haiku fork) apps as HVIF vector icons - symbols for menus, buttons, tool bars, tab bars and list rows, colored sidebar badges, application icons and document icons. Finds the right symbol for an action, fits it to the pixel grid so it is sharp at 100, 125, 150, 175 and 200 % scaling, previews it on light and dark, and writes the rdef resource or C header plus the Be API code to show it. Use whenever a UI needs a new or better icon, glyph, symbol, badge or app icon, when icons look blurry, uneven, too thin or unclear, when replacing hand-drawn BView or BShape glyphs or PNG icons, or when reviewing the icons of an app. Works together with airos-native-ui and airos-mobile-ui.
---

# air/OS icons

An icon does one job: someone who has never seen it names the action or the
thing at 16 pixels, in light and dark mode, at any display scale. The three
usual reasons it fails are a vague picture, edges that fall between pixels,
and code that turns the vector into pixels too early. This skill has a tool
or a rule for each.

`scripts/airicon.py` (Python 3, nothing to install) turns SVG drawings into
HVIF, the vector format air/OS uses. **Never draw a glyph with BView or
BShape calls, and never ship a PNG:** both blur at 125 to 175 %.

## Which kind

| Kind | Use | Colors | Size (12 pt font) |
|---|---|---|---|
| **symbol** | an action or thing in a menu, button, tool bar, tab bar, row | one, taken from the text around it | 16; 24 in tool bars |
| **badge** | a category in a sidebar or settings page | white symbol on a colored tile | 28 or 32; 36 in a page header |
| **app** | a program or a document type | full color, with volume | 16 to 64 and up |

## Workflow: symbols and badges

1. **List every icon the window needs, with its meaning in a few words**, before
   making any. Two rows that would get the same picture need a better
   distinction or no icon. Does it need one at all? A text button is better
   than a symbol that has to be explained.
2. **Pick each symbol in `references/symbol-catalog.md`**: one meaning, one
   symbol, across all apps. Not listed: `airicon.py find WORDS -o found.png`,
   look at the picture, choose. Search for what the picture shows ("folder",
   "clock"), one or two words at a time, not for the command's name. Draw your own only when the library has
   nothing (`references/symbols.md`).
3. **Make the sources** in the program's `icons/` directory, and commit them:
   ```sh
   airicon.py get folder-open -o icons/open.svg
   airicon.py badge microphone --color '#DC3C30' -o icons/input.svg
   ```
4. **Look at them, then measure them:**
   ```sh
   airicon.py sheet icons/*.svg --set -o set.png     # side by side
   airicon.py sheet icons/open.svg -o open.png       # every scale, zoomed
   airicon.py check icons/*.svg
   ```
   Open the PNG with the Read tool every time. `check` finds blurred edges,
   closed gaps, low contrast and look-alikes. It can't tell whether the
   picture is the right one. Fix the warnings, or know why one is fine.
5. **Build and use:**
   ```sh
   airicon.py build icons/*.svg --rdef Icons.rdef    # or --header IconData.h
   ```
   Show them with `assets/VectorIcons.h` (`references/integration.md`), with
   a tooltip and an accessible name wherever there is no label.
6. **See it run** on air/OS at 100, 125, 150 and 175 %, light and dark, with a
   larger font. Capture device pixels (`docs/airos/scaling/devshot.cpp`): an
   ordinary screenshot is scaled down and hides blur.

## Workflow: application and document icons

1. Write down the one object that stands for the program, and the one accent
   that makes it recognizable at 16 pixels.
2. Start from an example in `assets/examples/` (`app-journal.svg`,
   `app-backup.svg`, `file-journal.svg`) and
   follow `references/app-icons.md`: seen from slightly above, light from the
   top left, dark outline, soft shadow, a simpler drawing at small sizes.
3. `sheet` and `check` as above. Compare it on one sheet with the icons it will
   sit beside: `airicon.py sheet --set --kind app mine.svg other.hvif -o c.png`.
4. `airicon.py build app.svg --rdef Icon.rdef` writes `resource vector_icon`. Build
   it alone, in a file of its own: next to other icons it becomes a numbered
   resource like them. Keep it outside `icons/`.

## Rules that matter most

- **Meaning first.** Show the object or the result, not a metaphor about it.
  One idea per icon. No letters or words, except the established B, I, U.
- **Different things look different in outline**, not only in color or in a
  small detail. Squint at the set sheet.
- **One family per window.** All symbols from the same library, at the same
  size and weight. Don't mix filled and outlined ones, except to show on
  and off.
- **Logical sizes are multiples of 4** (16, 20, 24, 28, 32, 36, 48). Those are
  whole pixels at every 25 % step: 18 is 22.5 at 125 %. `VectorIcons::Size()`
  keeps it so for larger fonts.
- **Let the system scale.** A bitmap filled by `BIconUtils::GetVectorIcon()` is
  drawn again as a vector at the display's density, until somebody changes
  its pixels. So recolor the *data* (`VectorIcons::CreateSymbol()`), don't
  tint the bitmap, and don't use `B_BITMAP_ACCEPTS_VIEWS` for icons.
- **Color comes from the interface.** A symbol takes the color of the text
  beside it, and is made anew on `B_COLORS_UPDATED`. State never depends on
  color alone.
- **Badges:** white on a tile dark enough for 3:1. One color per category.
  Single items such as devices share one gray, so the colors keep meaning
  something.
- **An icon supports a label.** Give a menu symbols only where they help to find
  a command, then to its whole group.

## Reviewing icons

Collect what the program shows (`airicon.py sheet --set *.hvif`, and
`airicon.py info` for what a file holds), and take a device-pixel capture at
150 %. Then ask, in this order:

1. Would a stranger name it? Do two different things share a picture?
2. Is it sharp at 125 to 175 %? If not: is it drawn by a view, tinted after
   rendering, an odd logical size, or a drawing off the grid?
3. Does it follow dark mode, the selection and the disabled state?
4. Do size, weight and family match its neighbors?
5. Tooltip and accessible name?

Search the code for `B_BITMAP_ACCEPTS_VIEWS`, `BShape`, `StrokeArc` and
`GetBitmap("…png")` near icons.

## References

- `references/symbol-catalog.md`: action → symbol, and pairs that get confused.
- `references/symbols.md`: drawing your own, small sizes, badges.
- `references/app-icons.md`: application and document icons.
- `references/integration.md`: rdef, header, buttons, tool bars, menus, own
  views, Mobile Kit, license note.
- `references/pipeline.md`: the tool's options, the SVG it reads, how fitting
  works, what the renderer does.

Icon-O-Matic opens every `.hvif` this makes, for a person who wants to change
one by hand. The SVG then no longer matches: keep one of the two as the source.
