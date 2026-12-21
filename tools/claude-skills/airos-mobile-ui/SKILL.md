---
name: airos-mobile-ui
description: Design, build, adapt, review and test the phone and tablet (touch) presentation of native air/OS apps with Mobile Kit (headers/os/MobileKit.h), MobileShell and the Be API, applying Apple's iOS/iPadOS HIG (navigation, modality, touch targets, gestures, keyboards, feedback) in the air/OS Mobile style. Use when adding or changing a mobile layout, choosing Mobile Kit controls, wiring PrepareWindow, B_MOBILE_VIEW_CHANGED or idiom changes, building a touch preferences panel, refreshing a vendored MobileKit.h, or checking a mobile UI in MobileShell, QEMU or MobilePlayground visual tests. Use airos-native-ui for the desktop window, and airos-icons for glyphs, badges and app icons the kit does not have.
---

# air/OS mobile and tablet UI

The touch layout is a **second presentation of the same window**, not a
second app. One running Be application shows its desktop layout normally.
Under MobileShell (air/OS Mobile, a folded convertible, a tablet) the same
window loses its border, fills the screen between the shell's panels, and
shows a touch root built from Mobile Kit. The model, the selection, the
drafts, the playback and the document stay in the same objects throughout.

Mobile Kit is header-only (`headers/os/MobileKit.h`, `B_MOBILE_KIT_VERSION`
7 on current master). Its controls are native `BView`s and `BControl`s that
send ordinary `BMessage`s. They draw in air/OS Mobile's own webOS-like
style: slate bars, an accent tint, the graphite or aluminium skin. Take
Apple's iOS and iPadOS guidance on **behavior** (navigation, modality,
targets, gestures), and Mobile Kit's look for **appearance**. Never imitate
iOS visuals.

## Workflow

1. **One task end to end.** Pick the most frequent mobile task. Find its
   desktop command, model and error path, and keep those authoritative. Read
   the app's `AGENTS.md` and build instructions. In the Haiku tree, read
   `docs/airos/MOBILE-KIT.md`, `MOBILE-DESIGN.md`, `MOBILE-SHELL.md` and
   `MOBILE-PREFERENCES-PANELS.md`.
2. **Find the header the compiler actually uses.** Apps often vendor
   `MobileKit.h`. Run
   `python3 scripts/audit_mobile.py APP --kit HAIKU/headers/os/MobileKit.h`
   from this skill's directory. It lists vendored copies (with version and
   hash) and every adoption hook in the app. Search *that* header for each
   class and message field before you use it.
3. **Design the touch layout.** Choose the structure by idiom: a phone gets
   one column with a navigation stack, a tablet a list beside its detail. Then
   pick controls. See `references/touch-design.md` (Apple's iOS/iPadOS HIG
   adapted, with the Mobile Kit metrics) and `references/mobile-kit-catalog.md`
   (need → class → desktop and Apple equivalents).
   For icons, take the kit's `B_GLYPH_*` first. Where it has none, make a symbol
   with the **airos-icons** skill and pass it as `BMobileKit::Icon`. Use the same
   symbol as the desktop layout.
4. **Connect the window.** Declare `MOBV`, call `PrepareWindow`, and handle
   `B_MOBILE_VIEW_CHANGED` and the idiom changes. Preserve state across every
   transition. See `references/adoption.md`. `assets/ReaderWindow.cpp` is a
   minimal dual-presentation window, run in both presentations under
   MobileShell.
5. **Test in MobileShell.** Use a phone-sized and a tablet-sized QEMU guest
   (or the X12 or Yoga), restart the shell with the app open, and quit it to
   check that the desktop comes back. For shared kit drawing, run the visual
   tests. See `references/testing.md`.

## Rules that matter most

- **Desktop first, touch second, one model.** Build the desktop layout in the
  constructor, add the touch root beside it, and switch between them. Both
  send the same command messages to the same handler. Never fork the model or
  the settings code.
- **Targets:** every touchable thing is at least `TargetSize()`
  (3.75 × the plain font size, 45 at 12 pt). Artwork sits centered inside
  that area, and adjacent targets don't overlap. Wrap desktop controls with
  `TouchTarget()`.
- **Navigation:**
  - Title and Back sit in the top bar. On a phone, frequent actions go at the
    bottom.
  - Back, Escape and the shell's edge-swipe all pop the same
    `NavigationController` stack.
  - Each tab keeps its own stack.
  - Don't nest modals, and don't open two sheets at once.
- **Every gesture has a visible alternative.** Swipe actions get an edit mode
  or a context menu. Long press gets a visible menu button. Pinch gets zoom
  buttons. Leave the shell's system gestures alone: edge Back, the bottom
  bar, the status bar pull-down.
- **Reversible over confirmed.** Use a Snackbar with Undo for reversible
  deletes (`ShowToast(owner, text, target, undo)`), and keep explicit
  confirmation for permanent ones. Swipe-to-dismiss is only for reversible
  operations, staged by stable ID.
- **Feedback states:**
  - `SkeletonView` while loading.
  - `EmptyState` for a successful query with no results.
  - `InlineBanner` for persistent or actionable problems.
  - A toast for brief confirmation.
  - Tones always come with words, never with color alone.
- **Keyboard on screen:**
  - Set `KeyboardTraits` (type, return key, capitalization) on each field.
  - Keep the focused field visible when the work area shrinks.
  - Add Previous, Next and Done accessories to multi-field forms.
- **Motion** uses `Motion::Toggle`/`Settle`/`Transition` and checks
  `ReduceMotion()` at the start of each transition. Direct manipulation
  follows the finger.
- **Icons are vectors.** `Icon::SetVector()` renders at the display's density and
  takes the skin's color. A bitmap or a glyph drawn by hand does neither.
- **Accessibility and locale:** name icon-only buttons
  (`MetalButton::SetAccessibleName`). Test large fonts, high contrast,
  right-to-left (the kit mirrors rows and navigation) and keyboard-only
  operation. Say "tap", not "click".

## Reviewing a mobile layout

Check, in order:
1. The task can't be finished by touch alone, or only through a hidden
   gesture.
2. State is lost on a presentation, idiom, rotation or keyboard change.
3. Targets are too small or overlap.
4. The navigation stack is inconsistent: Back doesn't match the visible Back
   button, or a modal stacks on a modal.
5. Feedback for slow, empty or failed states is missing.
6. Text is clipped with large fonts or long translations.
7. Colors or skin are wrong in graphite or aluminium, or icons are blurred,
   unclear, or differ from the desktop layout's.
8. The desktop layout doesn't come back exactly.

Cite the file and line and the Mobile Kit fix. Confirm on a running shell
where you can.
