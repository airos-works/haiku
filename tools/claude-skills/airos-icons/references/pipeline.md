# The tool and the format

## Commands

```
airicon.py find WORDS [-o found.png] [--limit N]
airicon.py get NAME [-o file.svg]
airicon.py badge NAME|symbol.svg --color '#…' [--ink '#fff'] [--share 0.75] [-o file.svg]
airicon.py sheet FILES -o sheet.png [--set] [--logical 16,24]
airicon.py check FILES [--logical 28,36] [--strict]
airicon.py build FILES [--hvif DIR] [--rdef FILE [--first-id 1000]] [--header FILE]
airicon.py info FILES
```

FILES are `.svg` or `.hvif`. `sheet`, `check` and `build` also take `--kind`,
`--sizes` and `--weight`, which override the attributes in the drawing. `--logical`
says which sizes the program draws: the sheet and the checks then cover them at
every scale. Without it they take 16 and 24 for symbols, 28, 32 and 36 for badges,
16, 32 and 48 for app icons. With `--set` all of the sizes appear below each icon. `check` exits with 1 on an error, and with `--strict` on a warning.

The symbols of the catalog are bundled. `find`, and `get` of any other
name, download the library once (1.3 MB, version and checksum are pinned) into
`/mnt/HaikuWork/.cache/airos-icons`, else `~/.cache/airos-icons`;
`AIRICON_CACHE` changes that.

## Attributes on `<svg>`

| Attribute | Meaning |
|---|---|
| `data-kind` | `symbol`, `badge` or `app`. Without it: black only is a symbol, the rest an app icon |
| `data-fit` | the pixel sizes to fit, or `none`. Symbols: 16 and 24 units at 100 to 200 %. Badges: 28, 32 and 36. App icons: none |
| `data-weight` | `light`, `regular`, `bold` |
| `data-sizes` (on any element) | the pixel sizes that show it: `20-`, `0-19`, `24-40` |

## SVG it reads

Paths (all commands), rect, circle, ellipse, line, polyline, polygon, groups,
transforms, fill, stroke with width, caps and joins, opacity, both fill rules,
`currentColor`, linear and radial gradients. Anything else (text, filters, masks,
clipping, images, `<use>`, CSS sheets) is an error that names the element, not a
silent gap. Convert text to paths, and cut holes instead of masking.

## Fitting

A line at 16 pixels is 1.33 pixels wide in the drawing: smeared over two or three.
For each size in `data-fit` the tool moves edges, line centers and the sides of
round shapes to whole pixels, as font hinting does. It keeps equal lines equal,
gaps open, symmetric drawings symmetric and circles round. Where a size has no room
for all of that, one line gets a pixel more than its neighbors: look at the zoomed
sheet, and remove a line there. All those
drawings go into the one HVIF, each visible at its own size (HVIF's level of
detail). Sizes between two of them use the nearer one, and larger ones the
original.

That costs about 100 bytes per size for a simple symbol, and 6 KB for the gear in
all ten sizes. When the size matters, reduce `data-fit`.

App icons are not fitted: with volume, a dark outline and slanted edges they don't
need it. `data-sizes` serves them better.

## HVIF

- The canvas is 64 × 64 units. At most 255 styles, paths and shapes, and 255
  points per path.
- Coordinates are exact to about 1/100 unit. Line widths are whole units: the tool
  enlarges a drawing and scales it down in the shape's matrix to get others.
- Shapes are filled by the non-zero rule. The tool turns even-odd holes around.
- Every edge is either at its place at one size, or it isn't: only separate
  drawings per size are sharp at all of them. HVIF's own rounding flag moves each
  point alone and bends curves; the tool doesn't use it.

## What the system does

- `BIconUtils::GetVectorIcon()` renders at the size of the bitmap, in linear light
  with 8 bits. Dark tones are coarse, and light on dark looks a little bolder.
- It leaves partly covered pixels multiplied by their opacity. A light edge on a
  dark background is slightly darker than in other systems. Opaque parts inside
  one icon (white on a badge) aren't affected.
- The bitmap remembers its vector. When app_server draws it at another scale it
  renders it again at `ceil(size × scale)` pixels.

The preview is a port of that renderer. Compared with the real one on 63 system
icons and 196 made here, the mean difference is below 1 of 255 in each
(`tests/compare_renderer.py` with `tests/build-hvif2raw.sh`). So the sheet can be
trusted for shape and sharpness, but the program still has to be seen running:
size, color and position are its own.

## Changing the tool

`python3 tests/test_airicon.py` needs no network. After a change to `fit.py`, also
look at a sheet of the whole catalog. A name used in `symbol-catalog.md` has to be
in `assets/mdi-subset.json`: the test says so.
