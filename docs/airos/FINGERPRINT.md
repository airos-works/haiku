# Fingerprint reader

air/OS uses the computer's fingerprint reader as the system's way to check
that it is the user: an application asks `fingerprint_server`, which shows
its own window ("*Summit* wants to sign in to webauthn.io with a passkey."),
waits for a finger and answers whether it was one the user enrolled. Summit
uses it for its passkeys, so a site's (or 1Password's) passkey sign-in is
confirmed by a fingerprint. Since master 24e1b948cc (2026-12-03), first on
the Lenovo ThinkPad X12 Detachable.

## Readers

Synaptics match-on-chip readers ("Prometheus"): USB vendor `06cb`, products
`00bd 00c2 00c4 00c6 00df 00e9 00f0 00f9 00fc 0100 0103 0104 0106 0107 0108
0109 010a 010b 010d 010e 0123 0124 0126 0129 015f 0168 0169 016c 0173 0174
019d 019f 01a0 01a4`, the list of libfprint's `synaptics` driver, whose
protocol (BMKT messages in the firmware's ACE command, LGPL-2.1, Copyright
2019 Synaptics Inc) the server's driver follows. They are in most business
laptops since 2019 (ThinkPads, Dell Latitudes, HP EliteBooks). Checked on
the X12 Detachable's `06cb:00bd` (firmware 10.1 build 4445936).

The reader keeps the prints itself and compares them itself: a finger's
template never leaves the chip, and the computer only hears which print
matched (by the ID it gave the print when it was enrolled). The prints
another system put there (Windows Hello's, on a laptop that came with
Windows) stay on the reader next to air/OS's; air/OS only accepts its own,
and a finger enrolled under Windows is "not recognized".

## Using it

**Fingerprint** preferences (Deskbar → Preferences) list the enrolled
fingers. *Add fingerprint…* picks a finger (those already enrolled are
greyed out) and asks for eight touches, the glyph lighting up ridge by ridge;
*Remove* asks first, then deletes the print from the reader and the list;
*Test* asks for a finger and says whose it was. The panel follows the server
(`B_FINGERPRINT_START_WATCHING`): a reader plugged in or out, or prints
changed by the command, show without reopening it.

In air/OS Mobile (`MobileShell`) the panel has a touch layout after the
iPhone's Touch ID settings (`FingerprintMobile.cpp`): the enrolled fingers
as rows, each opening a page with its name (typing a new one renames the
print) and *Delete fingerprint* (an action sheet confirms); *Edit* gives the
rows red delete buttons. *Add a fingerprint…* lists the fingers (those
enrolled have a check mark), then a page with a large glyph that fills in
touch by touch, what to do next and Cancel; *Test a fingerprint* says which
finger it recognized. *Use fingerprint for* says what asks for one (passkeys
in Summit, applications that ask); there is no setting per use, so these
are not switches. A window narrower than 18 touch targets is a phone (one
column, drilling down); a wider one shows the list on the left and the page
on the right, the test page when nothing else is open. A request started in
one layout goes on in the other.

The `fingerprint` command does the same from a Terminal:

```
$ fingerprint enroll right-index "Right index"
Touch the fingerprint reader.
Scan 1 of 8 done. Lift the finger and touch again.
...
Scan 8 of 8 done.
Enrolled the right-index finger (FP1-20261203-7-A25A3F29-user).
$ fingerprint verify "test it"        # the system's window asks
Recognized: right-index finger, Right index.
$ fingerprint                         # or: fingerprint status
Reader: Synaptics fingerprint reader (10.1)
Enrolled: 1 (right-index)
$ fingerprint list
right-index   2026-12-03 11:17  FP1-20261203-7-A25A3F29-user  Right index
$ fingerprint rename right-index "Work finger"
$ fingerprint delete right-index
$ fingerprint erase --yes             # every print on the reader, Windows' too
```

Fingers are `left-thumb` … `left-little`, `right-thumb` … `right-little`
(or 1-10, fprintd's numbering). An enrollment takes eight touches; one that
adds nothing ("move the finger a little") does not count. `verify` takes
`--no-prompt` (no window, the command line says what to do) and
`--timeout SECONDS`; Ctrl-C cancels.

The window (`VerifyWindow`) floats on every workspace over everything,
shows the asking application's icon and name, its reason, the fingerprint
glyph (blue while it waits, glowing while a finger is on the reader, green
on a match, red on a miss) and Cancel. Five fingers that are not known end
the request; Escape, Cancel and the asking application quitting end it too.

## For applications

`headers/os/app/Fingerprint.h` has the protocol: requests to a `BMessenger`
of `B_FINGERPRINT_SERVER_SIGNATURE` (`application/x-vnd.Haiku-fingerprint_server`,
started on demand by launch_daemon), answers and events as messages. Nothing
is linked, so an application that should also run on stock Haiku only finds
the messenger invalid.

```cpp
BMessage request(B_FINGERPRINT_VERIFY), reply;
request.AddMessenger("target", BMessenger(this));   // gets the events
request.AddString("reason", "unlock your vault");   // "<App> wants to unlock your vault."
BMessenger(B_FINGERPRINT_SERVER_SIGNATURE).SendMessage(&request, &reply);
// reply: "status" (B_OK, B_FINGERPRINT_NO_READER, B_FINGERPRINT_NO_PRINTS, ...)
// and "request" (int32, for B_FINGERPRINT_CANCEL)

void MyWindow::MessageReceived(BMessage* message)
{
	if (message->what == B_FINGERPRINT_EVENT
		&& message->GetInt32("event", 0) == B_FINGERPRINT_DONE) {
		if (message->GetInt32("status", B_ERROR) == B_OK)
			...	// it is the user: "finger" and "name" say which print matched
	}
	...
}
```

- `B_FINGERPRINT_GET_STATUS` answers at once, without the reader:
  `available`, `reader`, `enrolled` and one `finger` per print. Ask it before
  offering a fingerprint at all.
- `B_FINGERPRINT_VERIFY`: `target`, `reason`, `flags`
  (`B_FINGERPRINT_NO_PROMPT`: the application shows what is going on, from
  the events), `timeout` (default 60 s), `attempts` (default 5). Events:
  `PLACE_FINGER`, `FINGER_DOWN`/`FINGER_UP`, `NOT_RECOGNIZED`
  (`attempts_left`), `RETRY` (`retry`: lift the finger, or the scan was
  poor), then `DONE` with `status`.
- `B_FINGERPRINT_ENROLL` (`target`, `finger`, `name`): `ENROLL_PROGRESS`
  (`stage` of `stages`), `RETRY`, then `DONE` with the new print's `id`.
- `B_FINGERPRINT_RENAME_PRINT` (`id` or `finger`, `name`): a new name for a
  print; only the server's list keeps names, the reader is not asked (like a
  delete it still answers `B_FINGERPRINT_NO_READER` when no reader is
  plugged in).
- `B_FINGERPRINT_CANCEL`, `B_FINGERPRINT_DELETE_PRINT`,
  `B_FINGERPRINT_ERASE_READER`, `B_FINGERPRINT_LIST_PRINTS`, and
  `B_FINGERPRINT_START_WATCHING`/`STOP_WATCHING` (`B_FINGERPRINT_CHANGED`
  when a reader comes or goes or the prints change).
- Check that an event comes from the server (`message->ReturnAddress().Team()`
  is the server's team) before acting on a match: request numbers are
  small and counted up.

One request uses the reader at a time; others queue behind it (in the order
they came). A request whose target goes away is cancelled within a second.

## How it is built

```
headers/os/app/Fingerprint.h          the protocol
src/servers/fingerprint/              fingerprint_server
  FingerprintServer.*                 the BServer: USB roster, requests, events, the print list
  Reader.*                            one worker thread per reader, its job queue, idle power down
  FingerprintDevice.h                 a reader driver's interface (enroll, identify, delete, erase)
  SynapticsDevice.*                   the Synaptics driver (BMKT over USB bulk + interrupt)
  PrintGallery.*                      ~/config/settings/system/fingerprint/prints
  VerifyWindow.*, FingerprintView.*   the system's window and glyph
src/bin/fingerprint.cpp               the command
src/preferences/fingerprint/          Fingerprint preferences (uses the server's FingerprintView)
src/add-ons/kernel/drivers/bus/usb/usb_raw.*   timed bulk and interrupt transfers
src/kits/device/USBEndpoint.cpp       BUSBEndpoint::BulkTransfer/InterruptTransfer(..., timeout)
```

- The server is a `BServer`, not a plain `BApplication`: only that asks
  launch_daemon for the port it made for the on-demand service. As a
  `BApplication` the server read a port of its own while requests queued
  unread in launch_daemon's (`fingerprint status` timed out; Quick Look had
  the same trap).
- **Timed USB transfers.** A reader waits for a finger as long as it is
  asked to, and its interrupt pipe says nothing until something happens; a
  blocking `usb_raw` transfer could not be stopped (one transfer per device
  at a time, and closing the device does not end it). `usb_raw` has two new
  commands, `B_USB_RAW_COMMAND_BULK_TRANSFER_ETC` and
  `..._INTERRUPT_TRANSFER_ETC`, with a timeout: the transfer is cancelled
  when it runs out (`B_USB_RAW_STATUS_TIMEOUT`), and the wait can be
  interrupted. The USB Kit's `BUSBEndpoint` has `BulkTransfer()` and
  `InterruptTransfer()` with a timeout, `B_TIMED_OUT` when it ran out. The
  server polls the interrupt pipe in 400 ms slices, so a cancel takes at
  most that long.
- **Synaptics.** Open: `GET_VERSION`, `FPS_INIT` (result 103 = already
  initialised), then enroll (`ENROLL_USER`, progress 0-100 % mapped to eight
  stages), identify (`IDENTIFY_USER`; `ID_OK` carries the matched print's
  ID, 404 = no match, 213 = a finger or dirt on the sensor: lift and touch
  again), delete (`DEL_USER_FP`) and erase (`DEL_FULL_DB`). A cancel is the
  `CANCEL_OP` command, answered by the operation ending with 0x42. Fifteen
  seconds without a request power the reader down (`POWER_DOWN_NOTIFY`).
  The firmware cannot list its prints (`DB_CAPACITY` and the template list
  give a general error on 10.1), so the server keeps the list.
- **IDs** are `FP1-YYYYMMDD-F-RRRRRRRR-user` (finger, 32 random bits, the
  user's name, cut to the reader's 100 bytes): the reader's own key for a
  print. The list (`PrintGallery`, a flattened `BMessage`, mode 0600) maps
  them to fingers and names. A match on an ID the list does not have (a
  print of another system) counts as "not recognized".
- **Hot plug**: the server's `BUSBRoster` sees readers come and go; a
  request on a reader that goes away ends with `B_FINGERPRINT_NO_READER`.
- **Trace**: `touch ~/config/settings/system/fingerprint/trace` (or
  `FINGERPRINT_TRACE=1`) logs every message to and from the reader to the
  syslog (`fingerprint_server: > 0x61 seq 2, 0 bytes`).

## Security

- The reader matches on its own chip; the computer stores only IDs.
- The USB link is not authenticated: Synaptics' TLS pairing (libfprint does
  not use it either) is not implemented, so a device that pretends to be the
  reader could claim a match. A fingerprint here proves the user is at the
  computer, against a remote attacker or a page; it is no defence against
  someone with the hardware.
- The server's window cannot be drawn by a web page, and Summit only
  accepts events from the server's team.

## Summit and 1Password

Summit (its passkey sheet, `src/ui/PasskeyPrompt.cpp` and
`docs/webauthn-passkeys.md`) asks the server before it creates or uses one
of its passkeys, when a reader with an enrolled finger is there: the sheet
then has no confirm button, only "Touch the fingerprint reader to sign in",
and the finger is the passkey's user verification (the UV flag). A passkey
chosen in a sign-in field's autofill brings up the system's window. Without
a reader, or with nothing enrolled, the sheet's button confirms as before.

So everything that signs in with a passkey in Summit is confirmed by a
fingerprint: websites, and 1Password's own passkey sign-in to a 1Password
account. What does not work is 1Password's browser extension unlocking
itself "with biometrics": the extension asks the 1Password desktop app for
that (native messaging), and there is no 1Password app for air/OS.

## Checked (2026-12-03, X12 Detachable)

- `fingerprint enroll right-index`: eight scans in 14 s (three "move the
  finger a little"); `verify` recognized it (scores 81-97), the window's
  Cancel ended a verify (`B_CANCELED`, the reader got `CANCEL_OP`).
- Summit on https://webauthn.io: Register → "Create a passkey for
  webauthn.io?" with the glyph and Cancel only → finger → created;
  Authenticate → "Sign in to webauthn.io with a passkey?" → finger →
  "You're logged in!" (again with the merged code: a scripted press of the
  sheet's button did nothing, the finger signed in, score 97). The passkey
  chosen in the field's autofill brought up the system's window ("Summit
  wants to sign in to webauthn.io with a passkey."); only its timeout was
  tried there (the page went on waiting, the tab said why), not a finger.
- Fingerprint preferences: the list, the *Add fingerprint…* menu and *Test*
  (recognized the right index); enrolling and removing were done with the
  command, not the panel.
- After a restart with the repacked `haiku.hpkg`: the server starts on the
  first request, finds the reader and the print, and the panel runs from
  `/boot/system/preferences`.
