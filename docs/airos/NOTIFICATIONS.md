# Notifications that answer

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

The activation reply precedes the close reply. A template containing
only a message code works too. Include a stable identifier when handling
several notifications. Keep `button` and `by_user` free for the server.

Pass NULL for either reply you do not need. A close-only request keeps
the ordinary on-click launch behavior. Buttons require an activation
message. Omitting both messages or requesting buttons without an
activation message returns `B_BAD_VALUE`. An invalid target returns
`B_BAD_HANDLER`.

## Migrating existing senders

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
filters and sends accepted notifications to the shell. A banner appears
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
