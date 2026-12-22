# airView

airView shows images, and edits them. It took the place of ShowImage
(December 2026) and is part of the system in the same way: it is built from
`src/apps/airview` and comes in the `haiku` package.

It kept ShowImage's signature, `application/x-vnd.Haiku-ShowImage`, so that
file types, Tracker add-ons, the mobile shell and people's own preferred
applications still find it.

## What it does

- **Viewing:** opens on the first image right away; a raw photo or a big JPEG
  shows its built-in preview until it is decoded. The wheel zooms at the
  pointer, dragging pans, a double click goes between "fit" and "actual size".
  On a touchpad two fingers pan, and zoom with the Command or Control key.
  Arrow keys go through the folder, whose next image is loaded ahead. Pages of
  a TIFF, full screen, slide show, ratings, printing and *Use as background…*.
- **Formats:** what the installed translators read. PSD, WebP and raw photos
  come with the system (below).
- **Editing:** crop, turn by 90° and 180°, flip, resize, auto enhance, light and
  color sliders, and effects that work on the selection or the whole image:
  blur, pixelate, sharpen, and the distortions bulge, swirl, wave, ripple,
  lens, perspective and push.
- **Annotations** as in airShot: arrow, line, rectangle, ellipse, pen,
  highlighter, text, numbers, and *Hide details*. They stay objects that can be
  moved, resized, restyled and deleted until the image is saved.
- **Saving:** *Save* writes the format the file has, *Save as* every format a
  translator writes. A JPEG keeps its Exif data. The photo is upright in the
  file, and its orientation tag is reset to match.

"Actual size" is one image pixel for each pixel of the display, at every
display scale.

## Transparency

Transparent parts of an image show a checkerboard. The area around the image is
a solid color. When the desktop is composited, *View ▸ Translucent background*
lets what lies behind the window shine through there instead; it is off until
somebody turns it on. airView asks libbe for `is_composited_desktop()` when it
runs, so the same program works with an `app_server` that has no compositor; the
menu item is disabled there.

## How it is built

- `engine/` is plain C++17 without the Be API: pixels, rendering, filters,
  distortions, annotations, undo, and the reader for Exif data and built-in
  previews. All work is split among the CPUs. An edit is a step in a
  `Document`; steps that change no pixels, like
  annotations and adjustments, share one image.
- `CanvasView` renders the visible part of the image into a
  `B_DEVICE_PIXEL_BITMAP`, from a pyramid of smaller copies, so that the size of
  the image matters little for panning and zooming.
- `ImageLoader` decodes in its own thread, `ImageExport` saves.
- `Inspector` is the panel for crop, adjustments, effects and information.
- `icons/*.svg` are the sources of `IconData.h` and `Icon.rdef`
  (`airicon.py build`).

The engine's test runs on the build host too:

```sh
cd src/tests/apps/airview
c++ -std=c++17 -O2 -pthread -fsanitize=address,undefined \
	-I../../../apps/airview/engine EngineTest.cpp \
	../../../apps/airview/engine/*.cpp -o /tmp/EngineTest && /tmp/EngineTest
```

`EngineTest --benchmark` prints times for a 24 megapixel image.

## Translators

These changes came with airView and help every program:

- **PSD:** 32 bit float images, spot and other extra channels, transparency only
  when the file has it, no white fringe around transparent images.
- **Raw:** decoded from memory, with the camera's white balance and automatic
  brightness, by a current LibRaw (0.22.3) that knows cameras up to 2026, in its
  thread safe variant.
- **WebP:** pictures are written at once instead of line by line; tiny files are
  recognized.
- **GIF:** saving one freed the translator's settings, and the program crashed at
  the next image.

## Known limits

- LibRaw cannot decode Nikon's "high efficiency" files (Z 8, Z50 II). airView
  then shows the preview that the camera stored, and says so in the status bar
  ("Preview of a raw image").
- Images from air/OS CI have LibRaw 0.22.3 (`HAIKU_LIBRAW_PACKAGES_DIR` in
  `build/jam/BuildFeatures`). A build without it falls back to HaikuPorts'
  0.20.2 on x86_64, which knows no camera newer than 2020, and to Haiku's old
  dcraw code on arm64.
- A PSD is shown and saved as one flat image. One saved by Photoshop without
  "Maximize compatibility" has no such image in it, and shows up empty or white.
- Many texts are new and not translated yet; the ones known from ShowImage and
  other system programs are.
