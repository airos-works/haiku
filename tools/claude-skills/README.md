# Claude Code skills for air/OS user interfaces

Three Claude Code skills
for designing, building and reviewing air/OS user interfaces with the Be API:

| Skill | Use it for |
|---|---|
| [airos-native-ui](airos-native-ui/SKILL.md) | Desktop windows: windows, menus, dialogs, controls, the Layout API, text, color, dark mode, scaling, keyboard, drag and drop, accessibility, localization and a review checklist. |
| [airos-mobile-ui](airos-mobile-ui/SKILL.md) | Touch: the Mobile Kit, the air/OS Mobile shell, tablet mode, phone and tablet layouts that are a second presentation of the same window. |
| [airos-icons](airos-icons/SKILL.md) | Icons: symbols for menus, buttons and tool bars, sidebar badges, application and document icons. A tool that turns SVG into HVIF icons that are sharp at every display scale, with previews and checks. |

The two for windows combine:
- the Be Book and the Haiku Human Interface Guidelines;
- Apple's Human Interface Guidelines (macOS, iPadOS, foundations, patterns,
  components, inputs), as the reference for anything Haiku leaves open;
- what this fork adds: sheets, dark mode, display scaling, accessibility,
  notifications, the Mobile Kit (`headers/os/MobileKit.h`).

Each skill has a short `SKILL.md` plus references loaded on demand, and
examples that compile with the air/OS SDK:
- `assets/DocumentWindow.cpp` is a document app with a menu bar,
  save-changes sheet, recent files and saved window frame.
- `assets/ReaderWindow.cpp` is a list and detail window with desktop and
  touch presentations.
- `assets/IconGallery.cpp` and `assets/VectorIcons.h` show icons in a tool bar,
  a menu, buttons and a view of its own.

The examples were run on air/OS.

The icon tool, `airos-icons/scripts/airicon.py`, needs only Python 3 and works
without Claude too. Its tests: `python3 airos-icons/tests/test_airicon.py`.

## Install

```sh
tools/claude-skills/install.sh          # copies into ~/.claude/skills/
tools/claude-skills/install.sh --link   # symlinks, to follow this checkout
```

Claude Code picks the skills up from `~/.claude/skills/<name>/` in its next
session. It loads one by itself when a task matches its description, or you
can run `/airos-native-ui`, `/airos-mobile-ui` or `/airos-icons`. To share them with
everyone working in one repository, copy them into that repository's
`.claude/skills/` instead.

The Codex version of the mobile skill is in
[tools/mobile-kit/skills](../mobile-kit/skills/airos-mobile-ui/SKILL.md).
Both versions share `scripts/audit_mobile.py`: change it in one place, then
copy it to the other.
