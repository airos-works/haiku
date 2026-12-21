# Verifying and reviewing a window

## Build

- Follow the repository's own `AGENTS.md`. In this workspace:
  - Apps cross-compile with the air/OS SDK: `. /data1/airos/sdk/<arch>/env.sh`
    gives `CROSS`, `SYSROOT`, `TOOLS` and `MIMEDB`. Most apps have
    `tools/build-cross.sh x86_64|arm64`.
  - In-tree components build with `jam -q <Target>` in a generated build
    directory.
  - Summit-related builds run only on the summit build host.
- A GUI binary needs its resources embedded:
  - the `rdef` is compiled with `rc` and attached with `xres`, then
    `mimeset`.
  - It must carry `app_signature`, which matches the `BApplication`
    signature.
  - **A cross-built app without its signature resource hangs inside
    `AddChild`**, and nothing reports why.
- Check the SDK for each newer air/OS API you use (sheets, dark mode,
  `DeviceScale`, Mobile Kit version):
  `grep -r Name /data1/airos/sdk/x86_64/sysroot/boot/system/develop/headers`.
- **The test system must be as new as the SDK.** A binary built against the
  current SDK fails to start on an older install with
  `runtime_loader: Could not resolve symbol …`. For example, Mobile Kit 6
  calls `BScreen::Rotation()`, so on a lab machine last updated in November
  it fails at load. Compare the machine's build (`uname -v`) with the SDK's
  (`/data1/airos/sdk/<arch>/revision`, such as `hrev60207-3628-g…`). If
  the machine is older, update it or use a QEMU VM booted from a current
  CI image.
- A clean compile proves little about layout. Everything below needs the app
  running on air/OS.

## Run it

- **QEMU:** many apps carry `tools/vm/` scripts (`vm-up.sh`, `deploy.sh`,
  `app.sh`, `hey.sh`). `apps/photos/tools/vm/qmp.py` drives a VM from the
  host (`shot`, `click`, `move`, `type`, `key`, `hmp`), with `VM_DIR`
  pointing at the folder that holds `qmp.sock`.
  - Boot from a `qcow2` overlay over the CI image, never the image itself,
    in your own folder with your own VNC and QMP ports. Other sessions run
    VMs from the same image folders, so don't reuse theirs.
  - The anyboot image is a live system: choose **Try air/OS**, and expect
    anything written at run time to be gone after a reboot.
  - To get files in, serve them from the host
    (`python3 -m http.server`) and `curl` them from `10.0.2.2` in Terminal.
    Then `chmod +x` and run.
- **Lab machines** through their MCP server (for example the `x399` tools):
  - `app_launch` / `run_start`, `file_put`, `screenshot`;
  - `ui_windows`, `ui_tree`, `ui_find`, `ui_act` (press, type, key,
    set_value, show_menu…), `ui_wait`, `ui_text`;
  - `hey` for scripting.

  `ui_act` works on background windows without moving the pointer, so it
  can drive whole flows (menu item → dialog → field → default button) and
  `ui_tree` shows the resulting state.
- `hey` addresses apps by file name. `hey App quit` on Tracker or Deskbar
  preferences quits Tracker or Deskbar, not just the window.
- Screenshots from the MCP tool are in logical pixels. To judge rendering at
  150 % or 175 %, use a device-pixel capture (`devshot`, from
  `docs/airos/scaling`). Move the pointer away before a capture.

## Scenarios to exercise

1. **Main task end to end**, with real controls: mouse only, then keyboard
   only (Tab order, Return, Escape, shortcuts, menus with the keyboard).
2. **States:** first launch with no settings, empty, loading (slow network
   or a large folder), failed (offline, permission denied, corrupt file),
   populated, and huge (10 000 rows, very long names).
3. **Sizes:**
   - the minimum window size, a typical size, and maximized;
   - a saved frame restored on a smaller screen;
   - shrinking after growing.
   - After layout, compare each important label's `StringWidth(Text())`
     with its `Bounds().Width()`.
4. **Fonts:** a larger plain font (Appearance, for example 15–18 pt), and the
   longest translation available (German or Finnish), or pseudo-long strings.
5. **Appearance:** light and dark (`screenmode --dark-mode on` while the
   window is open, then `off`), and a custom accent color.
6. **Scale:** 100, 150 and 200 % (`screenmode --display 1 --scale 150`):
   - check that thin lines are even;
   - check that bitmaps are not blurry or pixel-doubled;
   - check that text fits.
7. **Sheets and dialogs:**
   - "Save changes?" on close and on quit, with Cancel keeping the window;
   - the file panels open as sheets and remember the last folder;
   - Escape cancels.
8. **Live updates:** change the underlying file or setting elsewhere, and
   confirm the window follows without losing the selection or scroll
   position.
9. **Accessibility:**
   - `ui_tree` shows a name for every control;
   - custom views show sensible `drawn_text` or their own nodes;
   - no keyboard trap exists.
10. **Mobile:** if the app declares `MOBV`, start MobileShell with the window
    open, quit it, and check that the desktop layout comes back with the
    same state (see the airos-mobile-ui skill).

Compare a screenshot against the reference system window (spacing, fonts,
control sizes, menu wording). Save evidence outside the source tree.

## Review checklist

Report the findings in this order, each with the file and line, what the user
experiences, and the fix.

**Blocking**
- [ ] A command is reachable only by gesture, hover, context menu or toolbar,
  with no menu item.
- [ ] Slow work runs on the window thread (the window freezes and doesn't
  redraw).
- [ ] Data can be lost: no Save prompt, a destructive default button, delete
  without undo or confirmation, settings overwritten on a read failure.
- [ ] A keyboard dead end: a control can't be reached by Tab, there's no
  default or cancel in a dialog, or the focus is lost after an action.
- [ ] The window can't shrink, opens off screen, or restores larger than the
  screen.

**Serious**
- [ ] Text is clipped or overlapping (translations, large fonts, real
  values); a label is truncated with no way to see the full value.
- [ ] Wrong control for the interaction: a check box as a button, radios for
  15 options, a text field as a label, tabs for modes, a scrolling form.
- [ ] Hard-coded colors or fonts; the window doesn't follow dark mode or a
  color change; color is the only signal.
- [ ] Pixel positioning instead of the Layout API; fixed sizes not derived from
  the font.
- [ ] Alerts used for information or success, Yes/No buttons, two alerts at
  once, an alert at launch.
- [ ] Untranslated strings (missing `B_TRANSLATE`), concatenated sentences.

**Consistency**
- [ ] Not sentence case; "..." instead of "…"; an ellipsis on commands that
  act immediately.
- [ ] Non-standard shortcuts or menu order; Quit not last in the leftmost
  menu; Settings without Command+,.
- [ ] Menu, toolbar and shortcut for one command disagree about the enabled
  or checked state.
- [ ] Insets or spacing differ from `B_USE_WINDOW_SPACING` and
  `B_USE_DEFAULT_SPACING`; labels and values don't share baselines; the
  buttons are not trailing.
- [ ] Icon-only controls without a tooltip and an accessible name.
- [ ] Two different things with the same icon; a symbol a stranger could not
  name; mixed icon families, sizes or weights.

**Polish**
- [ ] The empty state is a blank area; loading and stale states can't be told
  apart; units are missing.
- [ ] Icons drawn by a view, tinted after rendering or stored as PNG;
  bitmaps blurry at 150 % (look at a device-pixel capture); frames uneven; custom drawing not snapped.
- [ ] Tooltips repeat the label; error text is technical or blames the user.
