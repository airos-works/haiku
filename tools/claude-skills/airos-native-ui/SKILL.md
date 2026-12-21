---
name: airos-native-ui
description: Design, build, adapt or review native air/OS (Haiku fork) desktop application windows with the Be API (Interface Kit, Layout API, BMessage commands), following the Haiku and BeOS HIG plus Apple's macOS HIG where air/OS has adopted it. Use for any C++ BWindow/BView UI work in an air/OS app or system component, including window and menu structure, controls, layout and spacing, keyboard and focus, alerts and sheets, colors and dark mode, HiDPI scaling, localization, accessibility, and UI review or screenshot checks. Use airos-mobile-ui for the phone and tablet presentation, and airos-icons for every icon, symbol, badge or app icon the window shows.
---

# air/OS native desktop UI

air/OS is a Haiku fork. Its desktop apps are C++ programs on the Be API: one
looper thread per `BWindow`, controls that send `BMessage`s, and layout through
`BLayoutBuilder`. The house style is Haiku's: sentence-case labels, plain
system fonts, `ui_color()` roles and `BControlLook` drawing. air/OS adds dark
mode, fractional scaling, window sheets, an accessibility bridge and a touch
shell. Where Haiku's guidance is silent or dated, follow Apple's macOS HIG.
`references/principles.md` gives the rule for each conflict between the two.

## Workflow

1. **Name the task.** Who opens the window, and what to do? Rank the tasks as
   common, uncommon or rare. The common ones get the most visible, closest
   controls. The rare ones go into menus or settings, or are cut. Write down
   the first fact the person needs, the most frequent action, and what they
   consult only on demand.
2. **Pick a reference window** in the target tree (`src/apps`,
   `src/preferences`) that does a similar job, and read its code:
   - live data and plots: ActivityMonitor
   - grouped settings that apply immediately: Screen, Appearance, Mouse
   - a list with selection and keyboard handling: Tracker
   - a single document: StyledEdit
   - tabs and panes: Terminal
   - a list beside its detail: Mail, People, HaikuDepot

   If you can, run it next to your work on air/OS (QEMU or a lab machine) and
   compare screenshots.
3. **Compose the window.** Choose the window type and the menus, then map each
   task to a control and lay it out. Use `references/windows-menus-dialogs.md`,
   `references/controls.md` and `references/layout-text-color.md`.
   List the icons the window needs and make them with the **airos-icons**
   skill: it picks the symbol for each action and produces vectors that stay
   sharp at every scale. Don't draw glyphs in a `BView`, and don't use PNGs.
4. **Wire the behavior.** Give each operation one `BMessage` command. Menu
   items, buttons and shortcuts all send it to one handler. Keep slow work off
   the window thread, and make the focus, Return, Escape and Tab order
   deliberate. See `references/input-behavior.md`.
5. **Verify on air/OS.** Build with the SDK, run on the system, and check the
   window at narrow and wide sizes, with larger fonts, in dark mode, at 150 %,
   and empty, loading, failed and full. See `references/verification.md`.
   Cross-compiling cleanly proves little: the layout traps only show live.

Starting from scratch: `assets/DocumentWindow.cpp` is a skeleton that follows these
rules, compiled and run on air/OS. It has the standard menus, a layout-built
window, state that is saved and restored, asynchronous "Save changes?"
handling, live color updates and localization. Copy its structure, not its
placeholder names.

## Rules that matter most

- **Native first.** Use standard controls drawn by `BControlLook`, the system
  plain, bold and fixed fonts, and `ui_color()` roles. Draw your own `BView`
  only for content the kit has no control for: a plot, a map, a canvas, a
  timeline. Even then, keep the labels, scroll bars and menus around it
  native.
- **A menu bar carries every command.** Toolbar buttons, context menus,
  shortcuts and gestures are shortcuts to menu items, never the only way to
  reach a command. Disable an item that does not apply now instead of hiding
  it. A checkmark shows a toggle's state.
- **Words.** Use sentence case ("Save as…", "Find again"). Use the single
  ellipsis character (`B_UTF8_ELLIPSIS`) only when more input follows.
  Buttons and alert choices are verbs that name the result ("Discard
  changes", not "Yes"). Use no abbreviations and no jargon. Every visible
  string goes through `B_TRANSLATE`.
- **Layout from metrics.** Use `BLayoutBuilder` with `B_USE_WINDOW_SPACING`
  insets and `B_USE_DEFAULT_SPACING` (or the half or small variants) between
  items. Never position by pixels, and never assume a font size. Measure the
  real strings: translated, and filled with real values.
- **Don't block, don't nag.** The window thread never waits on disk, network
  or another app. Prefer prevention and Undo to confirmation. Ask only before
  data is destroyed for good. An error message says what happened, why, and
  what to do next, in everyday words.
- **Keyboard.** Every control is reachable with Tab. Command shortcuts follow
  the standard table. Return triggers the default button. Escape cancels a
  dialog. Focus goes somewhere useful when the window opens.
- **Appearance changes live.** Pair background and text roles, refresh cached
  colors and bitmaps on `B_COLORS_UPDATED`, and never use color alone to carry
  meaning. Test dark mode (`ui_dark_mode()`) and fractional scales.
- **Icons are vectors that say one thing.** Each symbol comes from the shared
  catalog in airos-icons, takes the color of the text beside it, and is
  re-rendered by the system at every scale. Two different things never share a
  picture. No icon is better than a vague one.
- **The window remembers itself.** Restore frame, column widths, splitter
  positions and the selection, and clamp the frame onto the current screen.
  Set sensible size limits, and check that the window shrinks again after
  growing.

## Reviewing an existing window

Work through `references/verification.md` § Review checklist, ordered by
severity: blocked or unreachable tasks, data loss, keyboard dead ends,
clipped or overlapping text, wrong control for the job, inconsistent wording,
and then visual polish. Name the file and line, say what the user sees, and
propose the Be API fix. If you can run the app (QEMU, or the `x399` MCP
tools' `screenshot` and `ui_tree`), check each finding on screen before you
report it.

## Look up, don't guess

The fork's headers are the authority on signatures:
`headers/os/interface/*.h`, plus `headers/private/interface` for
`BColumnListView`, `BSpinner`, `BAboutWindow` and `Accessible.h`, and
`headers/private/shared/ToolBar.h` (in `libshared.a`). Check the SDK an app
builds against (`/data1/airos/sdk/<arch>/sysroot/boot/system/develop/headers`)
before using anything added in air/OS. Older SDKs lack sheets, dark mode,
`DeviceScale()` and the newer Mobile Kit. The Be Book is still accurate for
the classic classes: https://www.haiku-os.org/legacy-docs/bebook/ . The Haiku
HIG: https://www.haiku-os.org/docs/HIG/index.xml . Apple's HIG:
https://developer.apple.com/design/human-interface-guidelines/ .
