# air/OS mobile design

Use this alongside [Mobile Kit](MOBILE-KIT.md) when implementing a touch presentation. The [public header](../../headers/os/MobileKit.h) defines the measurements and behavior. [MobilePlayground](../../src/apps/playground/) contains examples that run under MobileShell.

## Choose the layout

Start from the user's most frequent action. Keep the title and Back in the top bar. On a phone, put frequent actions near the bottom edge and let the content scroll between the bars. Give less frequent commands a labelled Actions button. On a tablet, give persistent context to a list and detail that are useful together. Keep selection, drafts and history by identity when moving between these layouts.

Use `WindowIdiom()` after adoption, `WatchIdiom()` for changes and `IsCompactWidth()` when evaluating available width. The breakpoint is 18 touch targets. A 12 point plain font gives a breakpoint of 810 layout units. A smaller tablet with large text can use the compact layout. Check the space left when the keyboard opens. A desktop window with the same width keeps its desktop controls.

## Measurements

Use the scaled plain font size as the unit. Round positions once in layout coordinates. BRect includes both endpoints. A circle centered at an integer pixel with a radius of 10 occupies 21 pixels. Share the center and inset by whole pixels to keep nested circles concentric.

| Use | Mobile Kit | At 12 pt |
| --- | --- | --- |
| Touch target and minimum row | TargetSize() | 45 |
| Artwork inside a target | ControlHeight() | 32 |
| Standard glyph | Metrics::GlyphSize() | 23 |
| Tight spacing, related elements | Metrics::Space() | 6 |
| Content inset | Metrics::Space(2) | 12 |
| Section separation | Metrics::Space(3) | 18 |
| Small, medium, large corners | Metrics::SmallRadius(), MediumRadius(), LargeRadius() | 5, 11, 15 |
| Pill | Metrics::PillRadius(face) | Half the inclusive height |
| Divider or normal border | Metrics::Hairline() | 1 |

Use a small corner on a check box or small inset, medium on buttons and segmented controls, and large on cards. Cap any radius at half the shorter side. Keep adjacent touch targets distinct even when the visible glyphs are small. Give the close affordance of a removable chip its own target.

Use `Metrics::Font()` to choose Title (bold at 1.2 times body size), Section (bold), Body (plain) or Caption (0.9 times body size). Read ascent, descent and leading from that font. Use their rounded-up sum for the line height. Center a single line on the baseline given by the vertical midpoint plus half the difference between ascent and descent. Measure translated text before constraining a control. Wrap explanations. Truncate a secondary label only when the complete value remains available. Avoid displaying fragments of adjacent picker rows.

Use `DrawGlyph()` in a square aligned to the artwork, or provide a template Icon. Check the optical center of asymmetric drawings and ensure a one-pixel gap remains between details at the smallest supported size. Leave room for the badge inside the clipping region. Check keyboard, photo, disclosure and Back symbols at native scale. Mirror directions, leading accessories and reading order with the locale. Keep time and media transport directions meaningful.

## Color and interaction

Use the system panel, field, document and list colors in pairs with their corresponding text colors. Use the current skin for buttons, tracks and selected surfaces. Test graphite and aluminium. Refresh cached colors on B_COLORS_UPDATED. `SetTint(window, color)` colors selections and fills in that window. Pick one app accent and check light and dark text against both ends of its gradient. Passing B_TRANSPARENT_COLOR restores the default. Prefer a 4.5 to 1 text contrast ratio and 3 to 1 for meaningful control outlines.

| Role | Tone | Meaning |
| --- | --- | --- |
| Count | B_TONE_NEUTRAL | General activity |
| Information | B_TONE_INFO | New or pending activity |
| Success | B_TONE_SUCCESS | Confirmed completion |
| Warning | B_TONE_WARNING | Needs attention |
| Error | B_TONE_ERROR | Failed operation or destructive action |

Pair tones with a word, symbol or count. Keep the same meaning throughout an app. Use an InlineBanner when the user needs time to read or act, a Toast for brief confirmation and a Snackbar for a reversible change. Show an EmptyState after a successful query with no results. Use a SkeletonView only while waiting for content.

A hover lightly marks the available target. Pressing changes the surface immediately. Moving outside cancels a tap. A selection persists after release. A focus ring identifies the keyboard target independently of selection. Disabled choices preserve their label and geometry and ignore activation. Give icons accessible names and expose choice states, numeric bounds and separate remove actions. Verify Tab, Space, Return, arrows, Escape and Back. Expose a visible alternative to every gesture.

Use the shared navigation stack for edge Back, the app's Back button and Escape. A short row swipe reveals the available actions. A full trailing swipe past 55 percent of the width can trigger an opted-in reversible dismissal. Keep permanent deletion behind explicit confirmation. Snapshot identities before offering Undo and reject expired events. A message that arrives during an Undo interval belongs to the new model.

## Motion

| Interaction | Duration |
| --- | --- |
| Switch | Motion::Toggle, 150 ms |
| Picker or drawer settling | Motion::Settle, 200 ms |
| Navigation, page or overlay transition | Motion::Transition, 240 ms |

Follow the finger directly during a drag. On release, evaluate cubic ease-out against elapsed time and stop the runner at the destination. Increase resistance beyond a scroll boundary and stop momentum at the edge. The Mobile preferences panel saves Reduce motion in the per-user Mobile_settings message. Query `ReduceMotion()` at the start of a transition. When enabled, go directly to the final position. Keep direct manipulation, explicit pull to refresh, timeouts, Undo and focus changes working.

## Visual regression workflow

Build `MobilePlayground` and `mobile_kit_visual_test` with jam. The latter is on the image guest test list. It checks interaction invariants and compares off-screen RGB fingerprints on x86_64. Run on a clean image with the release fonts and default system palette. A changed glyph, theme or font renderer can change a reference.

To review a drawing change in a separate process, quit the interactive playground, create a new output directory, then run the following in the guest.

```sh
mkdir -p /tmp/kit-review
MobilePlayground --visual-test /tmp/kit-review > /tmp/kit-review/candidate.txt
```

Check all differences at native size. The four profiles cover phone and tablet in both orientations, 12 and 15 point fonts, default and custom accents. Each renders both skins at rest, pressed, focused, selected and disabled. A fixture exercises multiple controls in the same state for comparison. Live keyboard focus still belongs to one view. Run the command twice and verify identical output. After reviewing intentional changes, replace the corresponding rows in `src/apps/playground/VisualReferences.h` for 100% and `VisualScaledReferences.h` for higher scales. Rebuild and run the guest test in both modes. The scaled desktop uses grayscale antialiasing even when the bitmap dimensions are fixed. Keep PNGs in the external review directory. Running `MobilePlayground --visual-test` without a directory compares against the compiled references.

Also check live windows. Bitmap fixtures do not exercise the mapping from logical coordinates to display pixels. On a single-display QEMU guest use `screenmode --display 1 --scale 125` and verify the result with `screenmode -d`. Repeat at 150%, 175%, 200%, 225% and 250%, then restore the original scale. Inspect the PNG at native size. Compare adjacent dividers, key gaps in both keyboard icons, toolbar edges and slider centers. Open Feedback and check that Compose clears the collapsed drawer. Include a narrow viewport and try changing scale while a page is open.

Use live QEMU checks for window placement, scrolling, text input, timing, long presses, shell notifications, rotation and restoration. Check input cancellation and replacement during a pending action. An off-screen fixture alone cannot exercise those paths.

## Codex

Install [airos-mobile-ui](../../tools/mobile-kit/skills/airos-mobile-ui/SKILL.md) by copying that skill directory into the user's Codex skills directory. It includes a dual-presentation window and a source audit script. Invoke it with `$airos-mobile-ui`.

## Claude Code

Run `tools/claude-skills/install.sh` to install [airos-mobile-ui](../../tools/claude-skills/airos-mobile-ui/SKILL.md) and its desktop companion [airos-native-ui](../../tools/claude-skills/airos-native-ui/SKILL.md) into `~/.claude/skills/`. It also installs [airos-icons](../../tools/claude-skills/airos-icons/SKILL.md), which makes the symbols and app icons both use. Claude loads them when a task matches, or you can call them with `/airos-mobile-ui` and `/airos-native-ui`. See [tools/claude-skills](../../tools/claude-skills/README.md).
