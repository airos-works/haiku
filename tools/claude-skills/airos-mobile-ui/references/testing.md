# Testing a touch layout

## Build

- Build the app itself and every kit consumer you touched. For in-tree kit
  changes that means all of `haiku.hpkg`, `MobilePlayground` and
  `mobile_kit_visual_test`.
- Check the executable carries `MOBV`: `SupportsMobileView`, or
  `listres App`.
- Make sure the binary includes the header version you expect: the audit
  script reports the vendored copies and their hashes.
- Run on a system at least as new as that header. Mobile Kit 6 needs
  `BScreen::Rotation()`. On an older install the app dies at load with
  `runtime_loader: Could not resolve symbol '_ZN7BScreen8RotationEv'`, so
  use a current CI image in QEMU or update the machine first.

## Run under the shell

- **QEMU, phone and tablet:**
  - Phone: `screenmode 720 1280`. Tablet: `screenmode 1280 800`.
  - QEMU's `-vga std` offers only the usual landscape modes, so the phone
    size silently stays at the old mode. Check with `screenmode` before
    trusting a phone run. If you can't get a portrait mode, test at
    1280 × 800 and say the phone width wasn't covered.
  - Inside the shell, desktop-only apps can't be brought forward. Terminal
    and Tracker have touch layouts since Kit 7 (2026-12-17), but the copies
    on an older image or a packagefs build without them are still
    desktop-only: run what you need over SSH, or before starting the shell,
    or quit it with `hey`.
  - A test build of an app that ships in `haiku.hpkg` (Terminal, Tracker)
    goes in `~/config/non-packaged/apps` (the launcher scans it) with its
    libraries in `%A/lib` beside it: `~/config/non-packaged/lib` is not
    searched before `/boot/system/lib`. Run `mimeset -f` after `scp`, which
    drops the file's attributes (its icon among them).
  - Start the shell with `/system/apps/MobileShell`. Give it back with
    `hey application/x-vnd.airOS-MobileShell quit`.
  - After a crashed shell, run `MobileShell --restore`.
  - The QEMU pointer is a USB tablet, so a click is a finger tap. Real
    drags, flicks and pinches need touch hardware: the X12 or the Yoga.
- **Lab tablets:** on the X12, the shell starts when the keyboard folio is
  detached, and `tabletmode --set tent|auto` changes the mode on the Yoga.
  Drive it with the MCP `ui_*` tools. They don't reproduce finger
  dynamics, so say so when drags were never exercised.
- **Preferences panels:**
  - Copy the panel to `~/config/non-packaged/preferences/` and start it.
  - Tracker's preferences need `libtracker.so` in
    `~/config/non-packaged/lib/` and Tracker restarted with `LIBRARY_PATH`.

## Scenarios

1. **Presentation round trip:**
   - Open a document on the desktop and note its frame and selection.
   - Start the shell and pick the window from the switcher.
   - Go home, launch a second supporting app, and open the keyboard in a
     text field.
   - Quit the shell.
   - Both apps must show their desktop controls, the same document,
     selection, draft and playback state, and the original frame.
2. **Shell restart with the app open:** the touch layout must come back
   without duplicate views or leaked transient windows.
3. **Idiom crossing:** rotate, or resize across 18 targets. The phone stack
   and the tablet split must swap, keeping the current item.
4. **Interaction:**
   - normal and cancelled presses (slide off the target);
   - drag thresholds and long holds;
   - swipe actions, and Undo before and after the timeout;
   - Back at the root (minimizes to the card);
   - Escape, Tab, Space and Return order with a keyboard;
   - disabled states.
5. **States:** loading (`SkeletonView`), empty (`EmptyState`), failure
   (`InlineBanner` with Retry), offline, and a long list with pull to
   refresh.
6. **Keyboard:**
   - The keyboard shows the right type and return key.
   - The accessory row works.
   - The focused field stays visible, and the primary action stays
     reachable.
7. **Accessibility and locale:**
   - Large fonts (15 pt and up). The breakpoint moves, so a small tablet may
     become a phone.
   - Long translations, right-to-left (mirrored rows, Back and leading
     accessories).
   - Reduce motion on (Mobile preferences), high contrast, both skins, and a
     custom accent.
   - `ui_tree` names every control.
8. **Scale:**
   - Check live windows at 125–250 %:
     `screenmode --display 1 --scale 150`, verified with `screenmode -d`,
     then restore the original scale.
   - Inspect at native size: dividers, keyboard icon gaps, toolbar edges,
     slider centers.
   - Change the scale while a page is open.

Look at screenshots at native scale with the pointer moved away. Check the
app's log for layout warnings and ownership errors (views deleted twice,
messages to dead targets).

## Visual regression (kit drawing changes)

- `mobile_kit_visual_test` is on the image guest test list. It checks
  interaction invariants and compares off-screen RGB fingerprints on
  x86_64. Run it on a clean image with the release fonts and the default
  palette.
- To review a change, quit the interactive playground and run:

  ```sh
  mkdir -p /tmp/kit-review
  MobilePlayground --visual-test /tmp/kit-review > /tmp/kit-review/candidate.txt
  ```

  The fixtures cover four profiles: phone and tablet, both orientations, 12
  and 15 pt, default and custom accent. Each is rendered in both skins at
  rest, pressed, focused, selected and disabled.
  - Run the command twice; the output must be identical.
  - Compare every difference at native size.
- After you review intentional changes, update the matching rows in
  `src/apps/playground/VisualReferences.h` (100 %) and
  `VisualScaledReferences.h` (higher scales). Rebuild and run the guest test
  in both modes. Running `--visual-test` without a directory compares
  against the compiled references.
- Keep PNGs and evidence outside the source tree.
- Bitmap fixtures don't exercise the mapping from logical to device pixels,
  timing, rotation, the keyboard or the shell. The live checks above are
  still required.

## Report

State:
- what was built, with exact revisions (app commit, Haiku commit, the kit
  version of any vendored copy);
- where it ran (QEMU size and scale, or which device);
- which scenarios were exercised, and which were not (for example "finger
  drags not tested: QEMU only").
