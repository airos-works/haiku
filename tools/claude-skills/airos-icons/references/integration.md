# Icons in the program

## Into the binary

**As resources**, the usual way in the Haiku tree, and best for many icons:

```sh
airicon.py build icons/*.svg --rdef Icons.rdef     # resource(1000, "open") #'VICN'
```

Add `Icons.rdef` beside the program's own rdef (`: media.rdef Icons.rdef` in a
Jamfile, one more file for `rc` in a cross build). Load by name, because the
numbers follow the file order:

```cpp
size_t size;
const void* data = be_app->AppResources()->LoadResource(B_VECTOR_ICON_TYPE,
	"open", &size);
```

`be_app` must exist, so not in a global constructor. A library or an add-on
uses its own `BResources`, or the header.

**As a C header**, for a small program, an add-on or a header-only kit:
`--header IconData.h` gives `kOpenIcon[]` for `open.svg`.

**The application icon** is `resource vector_icon`, written by `build --rdef` for a
single `app` drawing. **A document icon** is a `#'VICN'` resource the program
installs for its file type:

```cpp
BMimeType type("application/x-vnd.airOS-Journal-entry");
type.Install();
type.SetIcon((const uint8*)data, size);
```

After copying a program onto a system run `mimeset -f` on it, or Tracker keeps
showing the old icon.

Generated files name the command that made them. Commit them together with the
SVG sources.

## Onto the screen

Copy `assets/VectorIcons.h` into the program. `assets/IconGallery.cpp` uses all of
it and was run at 100 to 175 %, in light and dark (`tests/build-gallery.sh`).

```cpp
int32 size = VectorIcons::Size(16);		// follows the font, multiple of 4

// a button; a tool bar button (BToolBar::FindButton) works the same
BBitmap* bitmap = VectorIcons::CreateSymbol(kOpenIcon, size,
	ui_color(B_CONTROL_TEXT_COLOR));
button->SetIcon(bitmap);				// copies it, and makes a disabled one
delete bitmap;

// a menu item
menu->AddItem(new VectorIcons::MenuItem(B_TRANSLATE("Open…"),
	new BMessage(kMsgOpen), kOpenIcon, 'O'));

// a badge or a program's icon in a view of your own
fBadge = VectorIcons::CreateBitmap(kInputIcon, VectorIcons::Size(28));
VectorIcons::Draw(this, fBadge, BPoint(8, 8));	// whole coordinates
```

Make symbols anew when the window gets `B_COLORS_UPDATED`, and everything when
the font size changes. Keep bitmaps in members: rendering one in every
`Draw()` is slow.

Text color to use: `B_CONTROL_TEXT_COLOR` in buttons, `B_PANEL_TEXT_COLOR` in
tool bars and panels, `B_LIST_ITEM_TEXT_COLOR` and
`B_LIST_SELECTED_ITEM_TEXT_COLOR` in lists. The menu item picks its own.

Accessibility: a control without a label gets `SetToolTip()` and an accessible
name. A decorative icon next to its label gets neither.

## What makes it blurry

| Code | Why | Instead |
|---|---|---|
| Changing the pixels of a rendered icon | cuts its link to the vector | `CreateSymbol()` |
| `BBitmap` with `B_BITMAP_ACCEPTS_VIEWS` | never has a vector | `CreateBitmap()` |
| `DrawBitmap(bitmap, smallerRect)` | the drawing for another size is squeezed | a bitmap of the right size |
| `ComposeIconSize(16)` with a 14 pt font | 18 units are 22.5 pixels at 125 % | `VectorIcons::Size(16)` |
| Drawing at a fractional position | every edge is smeared | `roundf()` |
| A PNG, or a 32 pixel bitmap drawn at 24 | no other resolution exists | HVIF |

On a system older than the vector link the same code runs, and only looks as
soft as it did before.

## In Mobile Kit

Use the kit's `B_GLYPH_*` when it has the glyph. For another one:

```cpp
BMobileKit::Icon icon;
icon.SetVector(kSpeakerIcon, sizeof(kSpeakerIcon));		// a template: one color
icon.SetVector(kInputIcon, sizeof(kInputIcon), false);	// a badge keeps its own
button->SetIcon(icon);
```

A template uses only the symbol's shape, in the color of the glyphs around it, in
both skins and pressed or selected. It renders at drawing density by itself.
`MetalButton::SetIcon(const Icon&)` takes it: check the
`MobileKit.h` the program compiles with for the other controls. Build it from the same library name as on the desktop, so both
presentations show the same picture.

## License

Material Design Icons (Pictogrammers) are under the Apache License 2.0. `get` and
`badge` note the origin in the SVG: leave that comment in, and name the set
where the program lists its third-party parts. Don't copy Apple's SF Symbols or
another system's icons.
