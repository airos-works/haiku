# Application and document icons

The house style is Haiku's, a little calmer: `docs/airos/BRANDING.md` (Icon
style) and the Haiku icon guidelines
(https://www.haiku-os.org/development/icon-guidelines). Look at what exists
first: `airicon.py sheet --set --kind app` on the `.hvif` files in
`apps/*/resources` and `data/artwork/airos/icons`.

## The idea

- **One physical object** a person knows, that stands for what the program does:
  a mailbox, a clapper board, a stack of photos. A second object only if it is
  the tool used on the first (a camera and a pencil for screenshots).
- **One accent color** on a calm body. At 16 pixels the outline and the accent
  are all that is left, so they must be enough.
- Not a symbol on a tile. That is a badge, and in Deskbar it reads as a
  setting. An established logo is the exception.
- No text. No air/OS logo, unless it is a part of the system itself.

## The drawing

`viewBox="0 0 64 64"`. Copy `assets/examples/app-journal.svg` and keep its order:

1. **Shadow**: a small soft shape on the ground at the lower right, black fading
   to nothing.
2. **Outline**: the whole silhouette, filled and stroked in a very dark tone of
   the body's color (`#16211f`, not black). 4 units wide, 6 below 22 pixels:
   two paths, with `data-sizes="22-"` and `"0-21"`.
3. **Faces**: seen from slightly above and from one side. Uprights stay vertical.
   Horizontal edges fall away by about 1 in 6. Light comes from the top left:
   the top face is lightest, the front has a gradient from the top left to
   the bottom right, the side is darkest or in shade.
4. **Accent**, large enough to be 3 pixels wide at 16.
5. **Details** in a group with `data-sizes="24-"`: page edges, a highlight along
   an edge, screws, text lines.

### The small drawing

Most of the work goes into 16 to 23 pixels, where a unit is a quarter of a pixel.
Don't shrink the accent: replace it (`data-sizes="0-23"` beside `"24-"`). In
`assets/examples/app-backup.svg` the large drawing has a platter with a gradient,
an arrow, a hub, an arm and a light. The small one has a flat dark disk and a
flat bright arrow, with a line of 6 units in place of 5, a larger head, and
nothing in the middle. Rules that follow from it:

- flat colors with strong contrast in place of gradients;
- parts and gaps of at least 6 units (1.5 pixels), the accent at least 12;
- everything the accent doesn't need is left out;
- nothing changes place, so that the icon doesn't jump between sizes.

Keep the outline 3 units from the canvas edge, and fill the canvas: at least 52
of 64 units in one direction.

## Gradients

- Two stops, from light to mid. The system draws the transition with a soft
  S-curve and in linear light, so it is steeper in the middle than in a
  browser.
- Keep color channels above 28, or equal in both stops: darker values come in
  visible steps (0, 21, 28, 34, 39 …). `check` reports it.
- Light translucent colors turn out darker than in SVG. Paint an opaque mixed
  color instead. Translucent black is fine.

Judge the sheet, not the SVG in a browser.

## Does it work?

- On the sheet at 16 pixels: is the object still that object?
- On the dark background: the outline disappears there, so the faces have to
  carry the shape. `check` warns below 60 %.
- Beside its neighbors: same visual size, same light, same outline?
- Turned gray: do the parts still separate?

Below 5 KB is normal, and most need under 1 KB.

## Document icons

A document icon shows whose file it is: the shared sheet of paper with a folded
corner, plus the program's accent or object on it. Start from
`assets/examples/file-journal.svg`, and use the same colors as the app icon. A
page of text lines says "document". Replace them where the content has a shape
of its own (picture, table, waveform).
