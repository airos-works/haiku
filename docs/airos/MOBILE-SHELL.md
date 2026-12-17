# air/OS Mobile (the touch desktop of tablet mode)

A 2-in-1 folded into a tablet has no keyboard and no touchpad within reach,
and the desktop is made for both. air/OS Mobile is a second desktop for that
position: a home screen with large icons, applications that fill the screen,
buttons along the bottom to go home, switch and close, and a keyboard on the
screen. It is one program, `MobileShell`, that takes the desktop over while
it runs and gives it back, as it was, when it quits.

Automatic switching is experimental and off by default. It uses the tablet sensor ([TABLET-MODE.md](TABLET-MODE.md)).

## Started by

`tablet_server` ([TABLET-MODE.md](TABLET-MODE.md)) starts `MobileShell`
when a 2-in-1 laptop is folded into a stand, a tent or a tablet and the
Mobile preferences select **Open air/OS Mobile (experimental)**, and
asks it to quit when the machine is a laptop again. A shell that quits while
it is wanted is started again (three times per folding); after any exit,
`MobileShell --restore` puts back what a shell that died had changed. Automatic startup needs a tablet sensor. The Mobile preferences can also configure a manually started shell.

By hand, for testing on any machine:

```
$ /system/apps/MobileShell &                            # take the desktop over
$ hey application/x-vnd.airOS-MobileShell quit          # give it back
$ /system/apps/MobileShell --restore                    # after a shell that died
```

`MobileShell` is in `/system/apps` without an entry in the Deskbar menu, and
does not list itself among the running applications.

## What is on the screen

| Part | Source | What it does |
|---|---|---|
| Status bar | `Panels.cpp` | Clock, Wi-Fi strength, battery percentage and charging bolt, and a spinner while an application reports network activity. Pull it down, or tap either end, for the action drawer; a tap in the middle scrolls the front window's page to its top. Light or dark as the front window asks; hidden while that window is full screen. |
| Navigation panel | `Panels.cpp` | Task switcher, home and close buttons; the keyboard's button on the right. Swiping up from the button panel opens the task switcher. Gesture navigation is available in Mobile preferences. |
| Home screen | `HomeScreen.cpp` | Clock, favourite applications and a dock over the chosen picture or the workspace background, with a **Preferences** folder in the grid. An application's badge (a count or a word) is a red oval on its icon's corner. Swipe up (or tap the chevron) for the drawer with the applications declaring Mobile Kit support and the same folder among them by name; flick to scroll it, pull down to close it. |
| Preferences folder | `HomeScreen.cpp` | The preferences panels declaring Mobile Kit support, in one place. Mobile preferences also has a shortcut in the default dock. Its tile shows the first nine panels' icons in small. Tapping it opens the folder over the dimmed screen, after iOS: a rounded panel with the name and a grid of the panels (up to six columns, fewer on a phone), scrolled with a finger when they do not fit. A tap outside it, its ✕ or the Home button closes it. |
| Action drawer | `ActionDrawer.cpp`, `QuickSettings.cpp` | Date and time, Network, Keyboard, Screenshot, Settings (opens the Preferences folder), rotation lock, screen brightness, volume and audio output. Recent notifications stay below the controls after their banners expire. Tap a row to open it or choose one of its actions. Clear dismisses the list. |
| Task switcher | `TaskSwitcher.cpp` | A horizontal row of window previews over the wallpaper and dock. Hold and drag to arrange cards and make stacks. Desktop-only windows have a labeled card and can be closed. |
| Windows | `WindowTracker.cpp` | Each supported application window loses its border and fills the screen between the panels (above the keyboard while it is up). Windows that cannot be that size keep theirs, centred, with a line around them. |
| Edit menu | `EditMenu.cpp` | Cut, Copy, Paste, Select all, the application's own items for the field and … over a selection a long press made (see below). The buttons type the shortcuts (Alt-X, -C, -V, -A) through the keyboard add-on, so they work in any application; … clicks the secondary button where the finger was held, for the application's own menu. A finger coming down elsewhere puts it away. |
| Keyboard | `Keyboard.cpp`, `EmojiPanel.cpp`, `SwipeDecoder.cpp` | Comes up when a text field gets the focus and goes when it loses it. The globe key opens a menu of layouts: the system keymap; Terminal, with a row of Esc, Tab, Ctrl, Alt, Home, End and arrows; Corners, with symbols in the corners of the letter keys, typed by flicking a key towards one. Emoji in place of the letters. Swiping across the letters types a word. The field in front chooses the keys (see below). |

### Adjusting brightness and sound

Pull down the status bar. Tap a slider or drag its thumb to adjust screen
brightness or system volume. Sliding volume to zero mutes the mixer. Raising
it unmutes it. Tap **Audio output** to choose a device. The check mark shows
the current output. The choices are the same as in the Deskbar sound menu.

The drawer follows changes from the hardware keys and updates when devices
connect or disconnect. A control reads **Unavailable** when the system cannot
adjust it, for example on a display without backlight control.

### Using the launcher

Open **Mobile** in the dock to choose what happens when tablet mode starts, change the wallpaper or switch from buttons to gestures. In gesture mode, tap the center of the bar or swipe up to see cards. Tap the center again to resume the selected app, or swipe up again to see all applications. Swipe sideways along the bar to switch in card order. Swipe inward from a side edge to go back. At the root of a supporting app, Back returns to Card view. The keyboard toggle stays at the end of the bar.

### Arrange Home

- Hold an icon until it lifts. Release without moving for the shortcut menu, including Rename on a folder. Drag from Applications to place a shortcut on Home. The alphabetical list remains available.
- Drop on the center of another app to create a folder, or on a folder to add an app. A line beside an icon shows where a shortcut will go. Drag inside a folder to rearrange it or outside to move an app out. Empty user folders disappear. Preferences always lists the installed settings panels.
- Drag to either side of a dock icon to insert a shortcut. A full dock holds six apps. Drop a new app on a full slot to exchange their places. Drag an icon out to put it back on Home.
- Swipe sideways between pages. While dragging, pause at the left or right edge to turn the page. The shell stores shortcuts, folders and dock order in the user's Mobile_layout settings file.

### Card view

The gestures follow [Work with applications in the Palm Pre 2 User Guide](https://www.rogers.com/cms/support/pdfs/Wireless/English/Palm_Pre2_EN.pdf#page=30).

- Swipe left or right to browse the row. Tap a card, including the exposed part of a fanned card, to resume it. Flick down to open the center card. Tap the wallpaper to return to Home. The dock and the Applications chevron remain available.
- Hold a card until it turns translucent. Drop it onto another card to stack them, across the fan to change order, or in open space to separate it. Pause at an edge to reach a farther card. Use the grip below a stack to drag the entire group beside or onto another group.
- Newly opened windows from the foreground app and windows from processes it starts join its stack. The shell tracks individual windows, so returning to an app preserves the arrangement while the shell runs. A new shell starts a new card order.
- Flick up to dismiss one card. Tap Undo within six seconds to restore it. The normal quit request goes to the original window and the app handles any save prompt. The ✕ on the card sends the close request immediately.
- With a keyboard, use Left and Right to browse, Shift with an arrow to stack, and Option with an arrow to separate. Enter resumes, Delete dismisses, Z undoes and Escape returns to Home.

### Typing and editing

The System layout follows the current keymap. Tap **Typing** in the strip above the keys to choose a dictionary independently of the keymap. Auto follows the keymap or preferred language. English, French, German, Italian and Spanish support swipe typing, suggestions and spelling corrections. The same panel controls suggestions, autocorrect, swipe typing, double-space punctuation, key previews and an optional number row. MobileShell saves these choices in the user's `Mobile_keyboard` settings file.

- Tap **?123** for numbers and punctuation, then **#+=** for more symbols. Slide from **?123** or Shift to type one symbol or capital and return to letters. Double-tap Shift for caps lock.
- Hold a top-row letter for its small digit. Hold and slide for accented letters, currency, fractions and punctuation. Email and URL fields have a **.com** key. Hold the period for more endings.
- Tap a suggestion to finish a word. When the middle suggestion is a correction, tap the original spelling on the left to keep it. Space accepts an automatic correction. Press Backspace immediately to undo it. Double-tap Space after a word to end the sentence.
- Slide on Space to move the cursor horizontally or vertically. Hold Backspace to repeat. In ordinary text, drag left from Backspace until the strip offers to delete a word. Release to delete or slide back to cancel.
- Tap **Edit** for arrows, Home, End and the application's clipboard and undo shortcuts. Turn on **Select** to extend a selection with the arrows. Tap **ABC** to resume typing. Applications can supply their own strip buttons in place of the keyboard tools.
- Tap **Emoji** or use the globe menu for emoji, including skin tones, flags and families. Tap **Mic** to dictate through the default audio input, then **Stop** to finish. Recognition runs locally with an installed Neural Kit speech model for the keyboard language. Changing fields cancels the recording.

Secure Mobile Kit fields suppress predictions, dictation, key previews and automatic punctuation. Emoji entered there stay out of Recents. ASCII fields use US letters and omit non-ASCII alternatives, emoji and dictation. The phone pad includes a comma for a pause. The decimal pad uses the locale's separator.

Sizes follow the system's font size, so the shell scales with the rest of
the system (`Theme.h`), and the layout follows the screen: more columns and
the date beside the time on a wide screen, the phone-like arrangement on a
tall one. It lays itself out again when the screen changes (a tablet
turned): the panels, home screen and keyboard take the new size, the
applications' windows are fitted again, and an open drawer, task switcher or
edit menu is put away, as it shows the screen as it was.

## What applications ask of the shell (Mobile Kit 5)

The shell asks the window in front, and the window answers from what the
application set with the Mobile Kit (`docs/airos/MOBILE-KIT.md`):

- **Keyboard traits.** When a text field gets the focus the keyboard asks
  the window (`'mVkq'`, 50 ms to send, 150 ms for the reply) for the field's
  traits: a number, decimal or phone pad in place of the letters; @ (email)
  or / (web address) beside the space bar; the return key's word (Go,
  Search, Send, Done, Next, Join) on an accent-coloured key; shift on for the
  first letter, each word or every letter, and again after the end of a
  sentence; buttons such as Previous, Next and Done in the strip above the
  keys while no word is suggested. A tap on one sends `'mVki'` back to the
  field. Windows that do not answer get the plain keyboard. The keyboard
  tells the window in front its frame (`B_MOBILE_KEYBOARD_CHANGED`).
- **Edit menu items** come the same way, with the edit menu.
- **Status bar style, full screen** (`'mVsb'`), **network activity**
  (`'mVna'`, counted per application, so one that quits stops its spinner)
  and the **badge** (`'mVbd'`, only for the sender's own signature, kept until the shell restarts) are messages to the shell.

## Taking the desktop over, and giving it back

app_server has no window manager to plug in, so the shell does what the
Deskbar's window list does: it reads the list of windows a few times a second
and changes windows through their scripting properties (`Look`, `Frame`,
`Hidden`).

When it starts it

- hides the Deskbar's windows and Tracker's desktop window, and shows its own
  home screen in the desktop's place (Tracker stays on Home for its folder
  windows: tapping it opens the Home folder);
- switches supporting applications to their touch layouts and fits their windows to the work area, including dialogs that were prepared for it (`PrepareWindow`) before the shell started;
- minimizes desktop-only applications and keeps their cards in the switcher.

The capability declaration, window callback and touch controls are described in [Mobile Kit](MOBILE-KIT.md).

Before it changes a window it notes what the window looked like (its look, its
frame, whether it was minimized). The notes are kept in memory and in
`/tmp/mobile_shell_state` (`SavedState.cpp`), written whenever they change.

When it is asked to quit (`B_QUIT_REQUESTED`, or `SIGTERM`) it puts every
window back: look and frame as noted (moved onto the screen, and made
smaller where the application lets it, if the screen changed meanwhile), the windows it minimized for the home
screen up again in their order, windows that were minimized before still
minimized; then the Deskbar and the desktop reappear, and the notes are
deleted.

A shell that dies leaves the windows borderless and the Deskbar hidden.
`MobileShell --restore` puts things back from the notes without starting the
shell; a shell started again instead carries on from them, so the original
frames survive a restart of the shell. Notes from before the last boot are
ignored.

## The two input_server add-ons

Both are in every image and do nothing until a running shell asks
(`Protocol.h` has the details).

- **`mobile_keyboard`** (`src/add-ons/input_server/devices/mobile_keyboard`)
  types the keys the on-screen keyboard sends to its port, as a real keyboard
  would, so every application gets them. It takes keys only from the program
  that said hello to it, and only the mobile shell may say hello. It also
  tells that shell when a text field gets or loses the focus, which
  input_server learns from the windows but tells no one else.
- **`mobile_touch`** (`src/add-ons/input_server/filters/mobile_touch`) makes
  a finger on the applications' windows work as on a phone, inside the
  rectangle the shell gives it: the applications' windows, not the shell's
  own panels and keyboard. It only looks at events of touch screens and pens,
  only while the shell that asked is still running, and passes everything
  else through untouched.
  - A tap is a click (the release goes a moment after the press, for
    menus that poll the buttons).
  - A finger that moves scrolls what is under it instead of dragging or
    selecting, following the finger to the pixel, and a flick glides on,
    slowing down. A finger on a gliding page stops it without clicking. The
    scrolling goes out as wheel events carrying the distance three ways: in
    pixels (`be:wheel_pixel_delta_x/y`, which BView, BScrollBar and Terminal
    follow exactly), in fractions of a step of 100 pixels with the
    gesture's phase (`be:wheel_precise_delta_x/y`, `be:wheel_phase`, as from
    a touchpad: Summit scrolls by those) and in whole steps for everything
    else. A move mostly one way scrolls only that way.
  - A finger held still for half a second selects the word under it: one
    press, counted as a double click (`be:clicks_counted`, which app_server
    keeps and BTextView takes), held down, so dragging on selects more,
    word by word. When it lifts, the shell shows the edit menu over the
    selection. Over Tracker's windows, whose contents are icons, a long
    press is the secondary click (context menus) instead.
  - Where an application asked for direct touch (Mobile Kit's
    `SetDirectTouch()`, a drawing canvas), a finger is a mouse: the press
    goes out at once, the moves and the release as they come, with no
    scrolling, axis lock, selection or edit menu. The application sends the
    shell `'mVdt'` with its window's messenger, the view's rectangle on the
    screen and the flag, again whenever the rectangle changes; the shell
    passes the rectangles of the window in front (up to eight, clipped to it
    and to the work area) to the filter as `kMobileDirectAreas`. A shell or
    filter from before this ignores the message, and the finger scrolls.

One fix this needed is in the system rather than in the shell: the tablet
device add-on now sends the pointer's move before a press that lands
somewhere new. A finger does not hover before it lands, and app_server takes
a press's position from the last move, so presses on a touch screen landed
where the previous touch had ended.

## Limits

- Experimental. The first machine is the Lenovo Yoga 11e, where folding,
  taps and the keyboard have been tried with fingers; finger scrolling, the
  long press and the edit menu so far in a virtual machine, with QEMU's
  absolute pointer standing in for the finger.
- Windows are opaque on this desktop, which costs the shell what a compositor
  would give it: the drawer dims a screen capture. Card view keeps previews
  taken before minimization and requests a fresh redraw of one visible card
  each second while idle. A window unable to redraw offscreen keeps its
  previous preview or shows its application icon.
- Windows that cannot fill the screen (fixed-size ones, and ones whose
  application limits their size, such as some preferences panels) stay
  their size in the middle of it, over whatever was open before; one larger
  than the space between the panels is cut off at the bottom.
- A double tap does not open things that want a double click (icons in a
  Tracker window): taps on a touch screen are not counted as clicks by the
  HID driver, and app_server wants the second click within 4 pixels of the
  first.
- A finger drags slider and scroll-bar thumbs, color ramps and split-view
  dividers from the first movement. Dragging elsewhere scrolls. To drag a
  file, hold it still first.
- A long press on a link in Summit selects the link's word, and when the
  finger lifts where it was held the link is followed: WebKit clicks on any
  release of the primary button over what was pressed. Lift after dragging
  off it, or long-press beside it. (The phone way, a menu for the link,
  needs Summit to know about touch.)
- A long press on a list item opens it by double click unless the view
  registers a Mobile Kit long-press recognizer. In a prepared window the
  shell asks the view under the finger and its parents whether they handle
  the hold. The closest recognizer receives the hold through release.
- The keyboard follows text fields of native applications. Terminal asks for
  its own layout (`B_KEYBOARD_TERMINAL`); an older Terminal, which does not
  announce its text view, is known by name. Web pages in a browser do not
  announce theirs at all: use the keyboard button.
- Shell labels and the Terminal and Corners key layouts use English.
- Only applications from the applications and preferences directories are
  listed, including the non-packaged `apps` and `preferences` folders of
  `/boot/system/non-packaged` and `~/config/non-packaged` (a panel copied to
  a `preferences` folder there goes in the Preferences folder).

## Testing

- Build `jam MobileShell mobile_keyboard_test` and run `mobile_keyboard_test` in the guest. It drives the keyboard view at three widths and checks its output without sending keys to other applications.
- In a live field, try holding a letter and sliding to an accent, repeating Backspace, and changing fields during a press. Toggle the number row and restart the shell to check persistence and the application's work area. Check typed text and the selection in the application as well as the key labels.
- `src/apps/mobileshell/test/run.sh` checks swipe typing on the build host:
  3,000 words swiped with made-up fingers over the keys of a phone and over
  the wide keys of a laptop panel.
- The same script checks ordering, grouping, splitting, merging and removing
  windows in the card model. On a phone and tablet also try the gestures
  above, including a full dock, moving between pages, restarting the shell
  with open apps and closing a single member of a stack. Open the picture
  picker from Mobile preferences to check automatic stacking and returning
  to a modal window.
- In a virtual machine the pointer is QEMU's USB tablet, which the system
  takes for a pen: a press sent together with a jump of the pointer is what a
  finger looks like, a press held still is a long press.
- In a guest with two audio devices, select each output in turn. Reopen the
  list to check the mark, then cancel. Drag Volume to zero and back up,
  checking the gain with `setvolume`. Change it from the command line while
  the drawer is open. The slider should follow within a few seconds.
- Compare Brightness with `screenmode -B` before and after a drag on a
  supported display. Check the disabled row on a virtual display. Send a
  notification while the drawer is open and check that a slider drag
  crossing the notification list adjusts only the slider.

## Credits

air/OS Mobile is a port of [Renku Mobile](https://github.com/idumych/RenkuMobile)
(MIT License, © 2026 Renku Mobile contributors), a phone shell written for
Renku OS: the home screen, panels, drawers, task switcher, keyboard and swipe
decoder are its code, changed here to share a desktop with Tracker and the
Deskbar, to give it back, and to fit a tablet's screen.

- Swipe typing's words: the Google Books Ngram Corpus's most frequent English, French, German, Italian and Spanish
  words, as cleaned in
  [orgtre/google-books-ngram-frequency](https://github.com/orgtre/google-books-ngram-frequency),
  [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)
  (`tools/make-word-data.py` and `tools/make-latin-word-data.py` generate the dictionaries).
- The swipe trail's widths and timings are the defaults of AOSP's LatinIME
  (Apache 2.0).
- The Corners layout follows the idea of
  [Unexpected Keyboard](https://github.com/Julow/Unexpected-Keyboard), flicking
  a key towards its corners; none of its code or layouts is used.
- Emoji: Unicode's emoji-test.txt (Unicode License;
  `tools/make-emoji-data.py` makes `EmojiData.h` from it).

## Notification gestures

Use the plus button on a banner to read more and show up to three quick actions. A response delivers the existing one-based button number to the sender. Tapping the body still offers the full menu. Swipe horizontally across a banner or a notification in the drawer to dismiss it. Undo restores it to the drawer before the shell reports closure. Replacement notices have independent serial numbers.
