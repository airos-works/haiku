# Drawing symbols and badges

Draw only what the library lacks. A symbol of your own sits next to library
ones, so it follows the same rules.

## The drawing

- `viewBox="0 0 24 24"`, drawing inside 2 to 22. A square fills 3 to 21, a
  circle 2 to 22, a wide shape 2 to 22 by 4 to 20: those look equally large.
- Lines are 2 units wide, gaps at least 2. Outer corners have a radius of 2.
- Horizontal and vertical edges on whole units. Diagonals at 45°.
- Few parts. At 16 pixels a unit is two thirds of a pixel, and every line and
  every gap needs a whole one.
- One color. Use black: the program supplies the real one.
- Build on a known picture: a base object plus one mark (folder + plus). Cut
  the mark free with a gap of 2 units, so that it doesn't merge.

`assets/examples/symbol-sidebar.svg` is a complete one, drawn with lines.
Filled paths work as well.

## Small sizes

`build` fits the drawing to the pixel grid for each size, but it can't decide
what to leave out. Do that with `data-sizes`, in pixels:

```svg
<path data-sizes="20-" d="…"/>    <!-- from 20 pixels up -->
<path data-sizes="0-19" d="…"/>   <!-- a simpler replacement below that -->
```

`check` names the size at which a gap closes or a line gets thinner than a
pixel. Remove detail there first. Moving points comes second.

`data-weight="light"`, `"regular"` (the default) or `"bold"` on the `<svg>`
element shifts when a line becomes one pixel wider. Use one weight for a set.

## Badges

`airicon.py badge NAME --color '#…'` takes a library name or an `.svg` symbol of
your own and writes an editable drawing: a tile with a radius of 15 of 64, a
gradient that is 16 % lighter at the top, and the symbol in white at 75 % of
the width.

Colors in use, all with at least 3:1 to white:

| Color | Meaning in Media preferences |
|---|---|
| `#0074E6` blue | output, the main category |
| `#DC3C30` red | input, recording |
| `#A050D2` purple | mixing, adjusting |
| `#1C9646` green | MIDI |
| `#008AA8` teal | camera |
| `#C86A00` orange | warning |
| `#646E7C` gray | a single device or item |

A bright yellow, light green or light orange can't carry a white symbol: darken
it. `check` measures it.

Badges are fitted for 28, 32 and 36 units at every scale. If the program draws other
sizes, name their pixel sizes in `data-fit` (40 units: `"40 50 60 70 80"`), and
pass `--logical 40` to `sheet` and `check`. Fewer sizes make a smaller file.
