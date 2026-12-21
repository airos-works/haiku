# Design principles for air/OS

This file merges the Haiku HIG (2006, still the house style), the BeOS
tradition and Apple's current HIG. Apple's principles are paraphrased, not
quoted.

## The person and the task

- **Design for a named audience and its real tasks.** Sort the features into
  common, uncommon and rare. Common tasks are visible and need the fewest
  clicks. Uncommon ones go in menus. Rare ones go in settings, or are cut.
  Aim to suit about 80 % of the intended users well rather than all of them
  poorly.
- **Purpose and focus.** Each window does one job. Leave out what does not
  serve the job, and keep the details people need on demand one step away
  (a disclosure, a detail pane, an Info window).
- **Hierarchy.** The most important content gets the most space and the
  strongest position: top-leading, with the larger or bold type. Controls
  must not compete with content.
- **Familiarity.** Use controls and words people already know from the rest
  of the system. A control does exactly what its class implies. Check boxes
  are for independent on/off choices and radio buttons for one-of-many.
  Never use a text field as a label.
- **Agency.** People direct the work. Don't move focus, scroll, or open
  windows unless they ask. Guided flows can be skipped. Every action can be
  stopped, undone or reversed.
- **Feedback.** Every action shows its result at once. For an operation that
  takes time, show progress (determinate where possible) and keep the window
  responsive. Haiku apps have no busy cursor: use a thread and a progress
  indicator. Report completion where the person is looking, not in a modal
  alert.
- **Preventing errors beats reporting them.** Disable a command that cannot
  run. Refuse characters a field cannot take, rather than complaining after
  the fact. Choose sensible defaults, and keep OK disabled until the input is
  valid.
- **Forgiveness.** Undo for every edit. Trash rather than deleting at once.
  Confirm only for permanent destruction that cannot be undone. Preserve
  the user's data through any error.
- **Consistency over cleverness.** The same command has the same name,
  shortcut and position in every window of the app, and matches the system
  where the system has a convention.
- **Inclusion and accessibility from the start.** Use system fonts that
  honour the user's size, contrast that works in light and dark, full
  keyboard operation, accessible names for icon-only controls, and plain,
  inclusive wording. Never let color alone carry meaning.
- **Responsiveness is a feature.** One looper thread per window means a slow
  `MessageReceived()` freezes drawing. Load lazily and give results
  incrementally.
- **Live updates.** Reflect changes made elsewhere (files changed on disk,
  settings changed in another window) without asking for a reload. Node
  monitoring (`watch_node`, `BPathMonitor`) and messaging make this cheap on
  Haiku.

## When Haiku and Apple disagree

| Topic | air/OS rule | Notes |
| --- | --- | --- |
| Capitalization | **Sentence case** for menus, buttons, labels and window titles ("Save as…", "Open recent") | Haiku HIG and all system apps. Apple's title case is not used. |
| Menu bar | **In each window**, under the tab (`BMenuBar`) | There is no global menu bar. Deskbar's entry for the app only offers window management: show, minimize, close all, quit. |
| About | Put "About ‹App›" in Help if there is one, or else above Quit in the leftmost menu. Send `B_ABOUT_REQUESTED` to `be_app` and implement `BApplication::AboutRequested()` | Use `BAboutWindow` (private header, in libbe) or a small window. Never an alert holding a manual. |
| Settings | "Settings…" with Command+, | Haiku's apps (Terminal, ActivityMonitor) say Settings. The system panels in the Preferences folder keep their name. |
| Apply | **Immediately**, with Revert and Defaults | Haiku HIG. An OK/Cancel settings dialog only when one change depends on another. |
| Confirming before quit | Never "Are you sure you want to quit?" Ask only about unsaved documents | Both HIGs agree. |
| Alert buttons | The default (safe, likely) action is **rightmost**, Cancel to its left, and a destructive choice leftmost or apart | `BAlert`'s last button takes Return. Apple's trailing-default rule matches. |
| Dialogs attached to a window | **Sheets** (air/OS): `BAlert` and `BFilePanel` opened from a window's thread slide out of its tab | Apple's sheet model. Opt out with `SetSheetEnabled(false)` for a panel that must stay open beside the window. |
| Window controls | The decorator draws the tab, close and zoom. Never draw your own frame | Apple agrees. |
| Shortcut modifier | **Command** is the shortcut key (Alt or Command by keymap). Option adds a related variant. Shift reverses (Shift+Command+Z redo, Shift+Command+G find previous) | Don't use Control for app shortcuts: it is reserved for system and terminal use. |
| Busy indicator | No busy cursor: thread the work and show progress | Haiku HIG. Apple's spinning wait cursor is a failure state. |
| Settings storage | A flattened `BMessage` in `B_USER_SETTINGS_DIRECTORY` (`find_directory`), named after the app | Never hard-code `/boot/home`. |
| Full screen | Zoom (the tab button) fits the content. A real full-screen mode, if offered, is a View menu item with its own shortcut | |
| Toolbars | Optional. Use one for the most frequent commands only, each also in a menu | Not customisable by default. |
| Icons | HVIF vector icons. Objects with volume for programs, flat one-color symbols for commands, both made with the airos-icons skill | Apple's SF Symbols are not available: the symbol catalog in airos-icons takes their place. |
| Touch | Desktop windows keep desktop density. Touch layouts come from Mobile Kit under MobileShell | Apple: don't change density for touch. See the airos-mobile-ui skill. |

## Tone of the words

- Say what happened and what to do, not who is at fault. Not "Invalid input"
  but "The port must be a number between 1 and 65535."
- Address the person as "you". Don't use "we" in errors, and no "Oops".
- Use everyday words. "Disk", not "volume"; "picture", not "image object";
  "the program stopped responding", not "the team is blocked".
- Keep it short. Use a title plus one sentence of explanation, and no
  paragraph in an alert.
- Use the right verb for the device: "click" on the desktop, "tap" in a touch
  layout.
