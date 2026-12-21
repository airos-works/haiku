# Which symbol for which action

One meaning, one symbol, in every air/OS app. Take the symbol listed here; look
further (`airicon.py find`) only for something that is not. Every name is
bundled with the skill: `airicon.py get folder-open -o icons/open.svg`. The
names are those of Material Design Icons, the family Mobile Kit's glyphs come
from, so desktop and touch show the same picture. In a touch layout look for
the kit's own `B_GLYPH_*` first.

## Contents

[Document](#document) · [Edit](#edit) · [View](#view) ·
[Navigation](#navigation) · [State and feedback](#state-and-feedback) ·
[Media](#media) · [Sound and devices](#sound-and-devices) ·
[Network and sharing](#network-and-sharing) · [Things](#things) ·
[System](#system) · [Pairs that get confused](#pairs-that-get-confused)

## Document

| Action | Symbol | Not |
|---|---|---|
| New document | `mdi:file-plus` | a bare plus where several things can be new |
| New folder | `mdi:folder-plus` | |
| New window or tab | `mdi:tab-plus` | |
| Open | `mdi:folder-open` | an arrow |
| Save | `mdi:content-save` | a down arrow: that is Download |
| Save all | `mdi:content-save-all` | |
| Browse older versions, history | `mdi:history` | Undo's arrow |
| Restore a file, revert to an older version | `mdi:file-restore` | History: that only looks |
| Back up | `mdi:archive-arrow-down` | Save, Download |
| Print | `mdi:printer` | |
| Export | `mdi:export` | Share |
| Import | `mdi:import` | |
| Rename | `mdi:form-textbox` | the pencil: that is Edit |
| Duplicate | `mdi:content-duplicate` | Copy's symbol next to Copy |
| Move to Trash, delete | `mdi:trash-can` | a cross: that is Close or Clear |
| Archive | `mdi:archive` | |
| Properties, Get info | `mdi:information-outline` | the gear |

## Edit

| Action | Symbol | Not |
|---|---|---|
| Undo / Redo | `mdi:undo` / `mdi:redo` | Back and Forward |
| Cut / Copy / Paste | `mdi:content-cut` / `mdi:content-copy` / `mdi:content-paste` | |
| Edit | `mdi:pencil` | |
| Add to a list | `mdi:plus` | |
| Remove from a list | `mdi:minus` | the trash can, if nothing is deleted |
| Find | `mdi:magnify` | the same glass for Zoom |
| Find and replace | `mdi:find-replace` | |
| Select all | `mdi:select-all` | |
| Bold / Italic / Underline | `mdi:format-bold` / `mdi:format-italic` / `mdi:format-underline` | |
| Align left / center / right | `mdi:format-align-left` / `mdi:format-align-center` / `mdi:format-align-right` | |
| Bulleted / numbered list | `mdi:format-list-bulleted` / `mdi:format-list-numbered` | |
| Text color, colors | `mdi:palette` | |
| Insert a link / an image / a table | `mdi:link-variant` / `mdi:image-plus` / `mdi:table` | |
| Crop / Rotate left / Rotate right | `mdi:crop` / `mdi:rotate-left` / `mdi:rotate-right` | Refresh for Rotate |
| Mirror | `mdi:flip-horizontal` | |
| Draw / Erase / Fill / Pick a color | `mdi:brush` / `mdi:eraser` / `mdi:format-color-fill` / `mdi:eyedropper` | |

## View

| Action | Symbol | Not |
|---|---|---|
| As icons / as a list / as columns | `mdi:view-grid` / `mdi:view-list` / `mdi:view-column` | |
| Show or hide the sidebar | `mdi:dock-left` | the three lines of a menu |
| Sort | `mdi:sort` | |
| Filter | `mdi:filter-variant` | |
| Zoom in / out / to fit | `mdi:magnify-plus-outline` / `mdi:magnify-minus-outline` / `mdi:fit-to-page-outline` | |
| Full screen / leave it | `mdi:fullscreen` / `mdi:fullscreen-exit` | |
| Show / hide (a password, a layer) | `mdi:eye` / `mdi:eye-off` | |
| Light / dark | `mdi:white-balance-sunny` / `mdi:weather-night` | |
| Presentation, slide show | `mdi:presentation-play` | |

## Navigation

| Action | Symbol | Not |
|---|---|---|
| Back / Forward | `mdi:arrow-left` / `mdi:arrow-right` | Undo's bent arrow |
| Up one level | `mdi:arrow-up` | |
| Previous / next item | `mdi:chevron-left` / `mdi:chevron-right` | |
| Expand / collapse | `mdi:chevron-down` / `mdi:chevron-up` | |
| Home, start page | `mdi:home` | |
| Reload | `mdi:refresh` | Sync's two arrows |
| Stop loading, close, clear a field | `mdi:close` | |
| Menu | `mdi:menu` | |
| More commands | `mdi:dots-horizontal` | the gear |
| Settings | `mdi:cog` | sliders: they mean Adjust |
| Adjust, filters of a picture | `mdi:tune-variant` | |
| Opens in another window or app | `mdi:open-in-new` | |
| Bookmark / favorite | `mdi:bookmark` / `mdi:star` | both in one app |
| Recent items | `mdi:clock-outline` | History's arrow around the clock |
| Location | `mdi:map-marker` | |

## State and feedback

A state needs a shape of its own. Color comes on top, and words beside it.

| State | Symbol | Not |
|---|---|---|
| Done, selected | `mdi:check` | |
| Successful | `mdi:check-circle` | a green dot |
| Warning | `mdi:alert` | any mark in a circle |
| Error | `mdi:close-octagon` | a red dot; `alert-circle`: at 16 pixels its mark is Information's upside down |
| Information | `mdi:information` | |
| Help | `mdi:help-circle` | |
| Locked / unlocked | `mdi:lock` / `mdi:lock-open-variant` | |
| Pinned | `mdi:pin` | |
| Notifications / muted | `mdi:bell` / `mdi:bell-off` | |
| Waiting | `mdi:timer-sand` | for progress: use `BStatusBar` |
| Protected, security | `mdi:shield-check` | |
| Blocked, not allowed | `mdi:cancel` | |
| Excluded folders | `mdi:folder-off` | |

## Media

| Action | Symbol | Not |
|---|---|---|
| Play / Pause / Stop / Record | `mdi:play` / `mdi:pause` / `mdi:stop` / `mdi:record` | a circled variant for one of them only |
| Previous / next track | `mdi:skip-previous` / `mdi:skip-next` | |
| Rewind / fast forward | `mdi:rewind` / `mdi:fast-forward` | |
| Repeat / repeat one / shuffle | `mdi:repeat` / `mdi:repeat-once` / `mdi:shuffle` | |
| Playlist | `mdi:playlist-music` | |
| Volume / lower / muted | `mdi:volume-high` / `mdi:volume-medium` / `mdi:volume-off` | |
| Subtitles | `mdi:subtitles` | |
| Music / video / picture | `mdi:music-note` / `mdi:movie-open` / `mdi:image` | |
| Take a photo | `mdi:camera` | |
| Record video | `mdi:video` | |

## Sound and devices

| Thing | Symbol | Not |
|---|---|---|
| Sound output (the sound) | `mdi:volume-high` | |
| Loudspeaker (the device) | `mdi:speaker` | |
| Sound card, inputs and outputs together | `mdi:audio-input-stereo-minijack` | a loudspeaker, if it also records |
| Headphones / headset | `mdi:headphones` / `mdi:headset` | |
| Microphone / muted | `mdi:microphone` / `mdi:microphone-off` | |
| Mixer, levels | `mdi:tune-vertical` | |
| MIDI, keyboard instrument | `mdi:piano` | |
| Webcam | `mdi:webcam` | the photo camera |
| Display / television | `mdi:monitor` / `mdi:television` | |
| Computer / laptop | `mdi:desktop-classic` / `mdi:laptop` | |
| Phone / tablet | `mdi:cellphone` / `mdi:tablet` | |
| Keyboard / mouse | `mdi:keyboard` / `mdi:mouse` | |
| Game controller | `mdi:gamepad-variant` | |
| Disk / USB stick / memory card | `mdi:harddisk` / `mdi:usb-flash-drive` / `mdi:sd` | |
| Processor / memory | `mdi:chip` / `mdi:memory` | |
| Battery / power supply | `mdi:battery` / `mdi:power-plug` | |

## Network and sharing

| Thing | Symbol | Not |
|---|---|---|
| Download / Upload | `mdi:download` / `mdi:upload` | Save |
| Share | `mdi:share-variant` | Export |
| Send | `mdi:send` | |
| Mail / attachment | `mdi:email` / `mdi:paperclip` | |
| Chat, comment | `mdi:message` | |
| Call | `mdi:phone` | |
| Sync | `mdi:sync` | Reload |
| Cloud | `mdi:cloud` | |
| Web, language of a site | `mdi:earth` | |
| Wi-Fi / off | `mdi:wifi` / `mdi:wifi-off` | |
| Wired network | `mdi:ethernet` | |
| Bluetooth | `mdi:bluetooth` | |
| Server | `mdi:server` | |

## Things

| Thing | Symbol |
|---|---|
| Folder / file / text document | `mdi:folder` / `mdi:file` / `mdi:file-document` |
| Person / people | `mdi:account` / `mdi:account-group` |
| Calendar / schedule / alarm | `mdi:calendar-month` / `mdi:calendar-clock` / `mdi:alarm` |
| Log, activity | `mdi:text-box-outline` |
| Tag, label | `mdi:tag` |
| Book, dictionary | `mdi:book-open-variant` |
| Package, application | `mdi:package-variant-closed` / `mdi:application` |
| Script, source | `mdi:code-tags` |
| Terminal | `mdi:console` |
| Fault | `mdi:bug` |
| Database | `mdi:database` |
| Chart | `mdi:chart-bar` |
| Translation, input method | `mdi:translate` |
| Accessibility | `mdi:human` |
| Tool | `mdi:wrench` |

## System

| Action | Symbol |
|---|---|
| Shut down | `mdi:power` |
| Restart | `mdi:restart` |
| Sleep | `mdi:power-sleep` |
| Log out, quit | `mdi:logout` |
| Eject | `mdi:eject` |
| Update | `mdi:update` |
| Brightness | `mdi:brightness-6` |

## Pairs that get confused

When two of these are in one window, `airicon.py check` on both and look at
them at 16 pixels:

- **Reload, Sync, Rotate, Undo, Restart** are all bent arrows. In one toolbar
  keep at most two of them, and give the third a word instead.
- **Save, Download, Import** all point down. Download has the tray.
- **Search and Zoom** share the glass: only Zoom has a sign in it.
- **Output, loudspeaker, sound card**: the sound, the box and the plug are
  different pictures. Listing devices by the picture of what they do makes
  every row the same.
- **Close, Remove, Delete**: cross, minus, trash can, in the order of what is
  lost.

No symbol says "Apply", "Synchronize the selected calendars" or "Convert to
stereo". When a stranger would not name the action from the picture alone, use
a text button.
