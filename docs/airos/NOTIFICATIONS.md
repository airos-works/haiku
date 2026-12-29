# Notifications

## Recover a missed notification

Right-click the Deskbar clock and choose **Notification Center**. You can
also open it from the General tab in Notifications preferences. Select
a row to read its full text. Double-click or choose **Open** to use the
on-click destination or open the sending app. Choose **Actions** for
additional buttons while a reply is available.

**Dismiss** removes the selected item. To clear one app, pick it from
**Show** and choose **Clear app**. **Clear all** applies to the unfiltered
list. Closing the window leaves the history intact.

Notification Center holds the 50 most recent outstanding desktop
notifications in memory. Restarting the notification server clears the
history. A nonempty message ID replaces the previous entry only for the
same source signature and group. The updated entry moves to the top.
Opening or dismissing a banner also removes its history entry.

## Choose how an app interrupts you

In Notifications preferences, choose **Applications** on the desktop or
tap an app on mobile. The list includes up to 50 recent senders from
this server session. Open preferences again to see new senders, or use
**Add application**. The settings file stores apps you add or configure
explicitly. Removing an app restores default delivery. It can reappear
when it sends another notification.

| Setting | Effect on new notifications |
| --- | --- |
| Mute an app or turn off Allow notifications | Drop its notifications before sound, history or banner delivery |
| Turn off Show banners | Keep the notification in the center or drawer without a banner |
| Turn off Play sounds | Suppress the notification sound independently of the banner |
| Turn off Show banner previews | Show only the sender and a generic message in banners, including mobile Undo |
| Turn on Keep banners visible | Skip the timer for this app’s banners |
| Turn on Do Not Disturb | Silence sounds and hide banners across apps while retaining accepted notifications |

Previews are on and persistence is off by default. Hiding previews affects
only new banners. The full content and actions remain in Notification
Center or the drawer. This setting does not lock those views or prevent
someone from opening a notification.

A persistent banner ignores the app’s requested timeout. Dismiss or open
it as usual. Replacement, eviction and clearing still work. MobileShell
shows one banner at a time, so a newer banner can take its place and
opening the drawer hides it. Swipe dismissal still offers a timed Undo.

For a temporary pause, choose **For one hour** on the desktop or
**Pause for one hour** on mobile. The Do Not Disturb label shows the
local end time. Reopening preferences or restarting the service keeps
the original deadline. New notifications resume their usual behavior
at the deadline. Items received quietly remain in history.

Turning on the Do Not Disturb switch directly keeps it on until you
turn it off. Turn the switch off to end either kind of pause early.
Both modes preserve app settings and leave existing banners in place.
The master **Enable notifications** switch controls the service itself.

These controls cover a subset of [macOS notification settings](https://support.apple.com/en-ca/guide/mac-help/-mh40583/mac).
Scheduled Focus modes, lock-screen preview rules and cross-device
sync are separate work.

## Notifications that answer

Use `BNotification::SendWithReply()` when an open window needs to know
which action the user chose or when the notification went away.
`Send()` still works for simple notifications and on-click app launches.

```cpp
#include <Message.h>
#include <Messenger.h>
#include <Notification.h>
#include <StringList.h>

// In a handler attached to a looper
BNotification notice(B_INFORMATION_NOTIFICATION);
notice.SetTitle("Download finished");
notice.SetContent("report.pdf");
notice.SetMessageID("download-42");

BMessage activated(kDownloadAction);
activated.AddString("id", "download-42");
BMessage closed(kDownloadClosed);
closed.AddString("id", "download-42");

BStringList buttons;
buttons.Add("Open");
buttons.Add("Show in folder");
status_t status = notice.SendWithReply(BMessenger(this), &activated,
    &closed, &buttons, 10000000);
```

The caller owns the messages and labels. The call copies them into a
single request. The target must remain reachable to receive replies.
A successful send means the request went to the server. Notification
filters can still suppress it. The optional timeout uses microseconds,
with the same default as `Send()`.

| Event | Reply fields |
| --- | --- |
| Open the notification | The activation message with `button` (int32) set to 0 |
| Choose an action | The activation message with `button` set to 1 for Open or 2 for Show in folder in this example |
| Open, choose an action or dismiss | The close message with `by_user` (bool) set to true |
| Desktop timeout | The close message with `by_user` set to false |
| Replace a notification with the same ID in its group | No close reply for the replaced notification |

On the desktop, banner timeout ends the reply contract. Notification
Center keeps the text and ordinary on-click destination and discards
reply templates and buttons. Opening that entry cannot send a second
reply. An item delivered without a banner stays actionable until opened,
dismissed, replaced, evicted or the server stops. Eviction and shutdown
close outstanding requests with `by_user` cleared.

The activation reply precedes the close reply. A template containing
only a message code works too. Include a stable identifier when handling
several notifications. Keep `button` and `by_user` free for the server.

Pass NULL for either reply you do not need. A close-only request keeps
the ordinary on-click launch behavior. Buttons require an activation
message. Omitting both messages or requesting buttons without an
activation message returns `B_BAD_VALUE`. An invalid target returns
`B_BAD_HANDLER`.

### Migrating existing senders

Remove the private `Notifications.h` include and the manual archive.
The arguments replace the former `_reply:target`, `_reply:activated`,
`_reply:closed` and `_buttons` fields in that order. The serialized
protocol is unchanged. The reply templates belong to this send only.
Terminal uses this API for OSC 99 in `src/apps/terminal/TermView.cpp`.

Set an on-click app as a fallback when targeting older servers that
ignore the reply fields. Older desktop servers also ignore templates
without data fields, so include an identifier when supporting them.

Run `NotificationReplyTest` on the desktop for a replacement followed by
an automatic timeout. On either shell, pass `open`, `button` or `dismiss`
and follow the prompt. On mobile, swipe the banner away and let Undo
expire to test dismissal.

## MobileShell

While MobileShell is running, the notification server applies its usual
filters and hands accepted notifications to the shell. These appear in
the drawer instead of desktop history. When enabled, a banner appears
below the status bar. When its timer expires, the notification stays in
the action drawer. Tap the banner or its row to open it. Notifications
with extra buttons offer those actions along with Open.

The drawer keeps the 50 most recent entries for this shell session. A
matching source application, group and message ID updates an entry in
place in the history and moves it to the top. Opening or clearing an
entry sends the closed reply with `by_user` set. Eviction and shell
shutdown send it with `by_user` cleared. A replacement sends no closed
reply. The launcher and task switcher show the outstanding count for
each application. An application can set its own count or text with
`BMobileKit::SetApplicationBadge()`, including an empty badge.


## Verification

Build `NotificationHistoryTest` and `NotificationReplyTest` with the
notification server, Notifications, Deskbar and MobileShell. The first
test checks replacement boundaries, stale serials, eviction, expiry and
old settings. For an end-to-end check, enable Do Not Disturb and run
`NotificationReplyTest button`. Choose **Second** from the center or drawer.
Expect button 2 and a user close. Disable Do Not Disturb and repeat from
the banner.

To check banner style, run `notify --title Sample "Hello"` once to make
the sender appear. Open preferences, choose **notify**, disable previews
and enable persistent banners. Run the following command.

```sh
notify --timeout 1 --group Inbox --title "Travel" "Your room is ready"
```

After five seconds the banner should still be visible without the group,
title or text. Check the center or drawer for the original message.
