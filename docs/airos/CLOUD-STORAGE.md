# Cloud Storage

Cloud Storage keeps folders on this computer in sync with cloud storage
accounts: Dropbox, Google Drive, OneDrive, Box, pCloud, Proton Drive, MEGA,
iCloud Drive, Nextcloud, any WebDAV server and SFTP. It is in the Deskbar
menu's **Preferences** folder on every air/OS image (x86_64, arm64, Pi, Cubie,
riscv64).

It has three parts:

| Part | Where | What it does |
| --- | --- | --- |
| **rclone** | the `rclone` package, `/boot/system/bin/rclone` | Talks to the services and does the syncing. air/OS CI builds it from [airos-works/rclone](https://github.com/airos-works/rclone) (branch `airos`: upstream's release and the Haiku port) for all three architectures (airos-ci `deps/build-rclone.sh`). It is also the `rclone` command of the Terminal. |
| **cloud_storage_server** | `src/servers/cloud_storage`, `/system/servers/cloud_storage_server` | Keeps the accounts and their settings, runs rclone, decides when to sync, watches the folders, tells its clients what goes on. Runs without a window; syncing does not need the preferences open. |
| **Cloud Storage** | `src/preferences/cloudstorage`, `/system/preferences/CloudStorage` | The preferences panel: accounts, sign-in, folders, activity, settings. A client of the server and nothing more. |

The idea of a small desktop program on top of rclone's two-way sync is
[DriveCraft](https://github.com/fballiano/drivecraft)'s; nothing of its code
is here. This one is written for the Be API, and differs where the system
gives it better means: the server watches folders with node monitoring and
syncs when files change (DriveCraft syncs on a timer), recognizes an account's
folder by its node rather than its path, and is a server with a message
protocol any program can use.

## Using it

**Add…** opens the list of services. An account has a name and a folder; the
folder is `~/Cloud Storage/<name>` (`/boot/home/Cloud Storage/Dropbox`) unless
another one is chosen, and a folder that has files already is merged with the
account, never emptied.

- Dropbox, Google Drive, OneDrive, Box and pCloud sign in on the service's own
  web page: the browser opens it, and the window goes on when the service
  has let rclone in. The password never passes through air/OS. The page is
  served by rclone on `127.0.0.1:53682`, so one such sign-in runs at a time.
- Proton Drive, MEGA, iCloud Drive, Nextcloud, WebDAV and SFTP take a user
  name and password in the window. Passwords are stored by rclone in its
  obscured form (not encryption: see "Files" below).
- What a service asks beyond that (a two-factor code, which of several drives)
  is asked in the same window. A two-factor code is good for that sign-in
  only: it is not kept, and rclone renews the session it started (one
  session per account, shared by everything that uses the account: Proton
  revokes a session whose refresh token was used twice). The session is
  given up only when Proton turns it down, not when the network is not
  there yet (at boot); rclone notes the code it used and never sends it
  again. A session that is lost asks for a sign-in again, and while an
  account wants one, neither its sync nor Settings Sync goes to the cloud:
  Proton limits sign-ins per account, and once it answers 429 every
  computer of the account waits about an hour.
- Google Drive: Google wants each program to bring an OAuth client of its
  own. The fields for a client ID and secret may stay empty; rclone then
  warns that its shared client is being retired and asks whether to use it.

After the sign-in the window lists the account's folders. Unchecked folders
stay in the cloud only; files at the top of the account always sync. Nothing
is transferred before **Start syncing**. A folder that is unchecked later
keeps the copy it has on this computer, which just does not sync any more.

For each account the panel shows its state, the storage used (where the
service tells), the folder (**Open**, **Change…**), the direction, the folders
and what its syncs did (Activity, kept over restarts).

| Direction | What happens |
| --- | --- |
| Both ways | Changes and deletions on either side are carried over to the other (rclone `bisync`). |
| Download only | New and changed files come from the cloud; nothing is uploaded or deleted (`copy`). |
| Upload only | New and changed files go to the cloud; nothing is downloaded or deleted (`copy`). |

The settings at the bottom are for all accounts: sync as soon as files in a
folder change (five seconds after the last change), how often to look for
changes in the cloud (1 minute to 1 hour, or only on **Sync now**), start at
login, notifications, and upload and download limits.

## Settings Sync

**Settings Sync** keeps the accounts and settings of
applications (Mail, airCal, Summit with its extensions, Telegram, MSGA, Amp,
Proton VPN, network shares) the same on every computer that turns it on with
the same account and passphrase. They are kept encrypted in the hidden folder
`.airos-settings-sync` of the account, which the account's own sync leaves
alone. Below the accounts, a check box turns it on or off: turning it on opens
the Settings Sync dialog (which account, the passphrase), and **Settings…**
opens the same dialog later to choose which applications are synced, see
how each went, or sync now. [SETTINGS-SYNC.md](SETTINGS-SYNC.md) describes
it.

## What it will not do to your files

- **A first sync, and every sync after the folder, the direction or the
  folder selection changed, merges** and deletes nothing: files that exist
  on one side are copied to the other; of two different files with one name
  the newer one is kept (where the service has modification times).
- **A file changed on both sides is kept twice**: the newer one keeps the
  name, the other one is renamed `name.conflict1` (both get a suffix where the
  service has no modification times), on both sides.
- **A folder that is gone is not "everything deleted".** The server remembers
  which node the account's folder is (device and inode). If the path is
  missing, or a different folder sits there (the volume is not mounted and
  its mount point is empty, a copy was put in its place), the account stops
  with "Folder missing" and nothing is touched in the cloud.
- **Mass deletions wait.** A sync that would delete more than half of the
  files on one side stops (rclone's `--max-delete`); the panel says how many
  and offers **Delete and sync**. So does one in which no file of a side is
  as it was (bisync's "all files were changed": a clock that was set can do
  that), unless it is 20 files or fewer: in a folder with one document,
  editing the document is that.
- **A side that has lost all its files waits too**, and is told apart from a
  folder that is gone: the folder is there and empty, or the cloud is, while
  the other side still has the files. bisync stops there ("Cannot sync to an
  empty directory"). The panel says which side it is. Putting files back
  ends the wait by itself. **Delete and sync** deletes, on the other side,
  the files that both sides had at the last sync, and the directories that
  leaves empty; a file the other side got since then is not one of them, and
  is synced as usual afterwards.
- **Starting with nothing works.** bisync does not go on from a sync that
  left no file on either side ("Empty prior Path1 listing"); the sync after
  such a one is a merge again, which is the same thing when there was
  nothing.
- **Removing an account** removes the sign-in and stops the syncing. The
  folder and its files stay; nothing is deleted in the cloud.
- **Changing the folder** does not move files: the new folder is merged with
  the account, the old one stays as it is.
- A folder may not be the home folder, `~/Cloud Storage` itself, anything in
  `~/config`, the top of a volume, or inside another account's folder.

## Limits

- BFS attributes are not synced (no service has a place for them): a file
  comes back from the cloud without its attributes. Tracker's MIME sniffing
  gives files their types again.
- BFS keeps modification times to a quarter of a millisecond, rclone compares
  them to the second: a file that is changed again within the same second as
  a sync, to the same size, is not seen as changed until its time or size
  changes again.
- A plain WebDAV server has no modification times rclone can set and no
  checksums: files are compared by size, and conflicts keep both versions
  under new names. Nextcloud does not have this limit.
- rclone cannot mount a remote on air/OS (no FUSE in a program without cgo);
  everything here is real files in a real folder.
- The services that sign in on a web page need a browser on this computer
  (rclone's page is on `127.0.0.1`). The riscv64 image has none yet: there,
  the services that take a password in the window are the ones that work.
- One sync runs at a time, across all accounts.
- Symbolic links in a synced folder are skipped.
- A very large tree may run out of node monitors; changes are then found by
  the timed check only.

## Files

Everything is in `~/config/settings/CloudStorage` (mode 0700):

| File | |
| --- | --- |
| `settings` | A flattened BMessage: the settings and the accounts. Its `launch` field is what the `cloud-storage-autostart` job in `data/launch/user` looks at. |
| `rclone.conf` | rclone's configuration of the accounts: tokens and obscured passwords. The server's own; `~/config/settings/rclone/rclone.conf`, the configuration of the `rclone` command, is never read or written. rclone's obscuring is reversible: the file is as secret as the token it holds, hence the directory's mode. |
| `filters-<account>.txt` | The folders an account leaves out, as rclone filter rules, with temporary files of other systems (`.DS_Store`, `~$*`, ...). |
| `bisync/` | rclone's record of each folder pair after its last sync. |
| `activity` | What the syncs did (the last 500 entries). |
| `settings-sync/` | Settings Sync's state, waiting settings and backups ([SETTINGS-SYNC.md](SETTINGS-SYNC.md#files)). |
| `rclone.log` | rclone's log (2 MiB, one old file kept). |
| `rcd.team` | The team of the running rclone, so a later server can end one that was left behind. |
| `window` | The panel's position. |

rclone's cache is `~/config/cache/CloudStorage`.

## How the server works

The server starts `rclone rcd`, rclone's remote control daemon, with the
configuration above, and talks to it over HTTP on a port of the loopback
interface that was free at that moment, with a user name and a random
password it hands rclone in the environment for that run. (A Unix socket
would need neither, but the write overlay of a live system cannot hold one.)
Every call that reaches the network runs as an rclone job (`_async`) that the
server polls twice a second, so the server's one thread never waits for a
service.

| For | rclone call |
| --- | --- |
| a new account, signing in again | `config/create`, `config/update` with `nonInteractive`; rclone answers with questions (`State`, `Option`), which the server answers itself where the answer is obvious and passes to the client otherwise |
| the browser sign-in | `config_auth_no_browser` on the remote, `config/oauthstatus` for the page's address, which the server opens with `BUrl`; `config/oauthstop` to give up |
| the folders of an account | `operations/list` with `dirsOnly` |
| storage used | `operations/about` |
| a two-way sync | `sync/bisync` with `resilient`, `recover`, `maxLock 2m`, `conflictResolve newer`, `conflictLoser num`, `createEmptySrcDirs`, the filters file and the work directory; `resync` with `resyncMode newer` for a merge; `force` after **Delete and sync** |
| **Delete and sync** for a side without files | `operations/delete` on the other side with bisync's record of the last sync as `FilesFromRaw`, `operations/rmdirs` with `leaveRoot`, then a merge |
| a one-way sync | `sync/copy` with the filters as `_filter` |
| progress, what was moved | `job/status`, `core/stats` and `core/transferred` of the job's group; deletions and conflicts from bisync's output |
| limits | `core/bwlimit` |

An account is due for a sync when it was asked for one, when its files
changed and have been quiet for five seconds (`BPathMonitor`), or when the
interval is over. Changes during a sync and three seconds after it are the
sync's own downloads, or a file saved meanwhile: one more sync follows, which
finds nothing in the first case and is then the last. An account that waits
for a confirmation is looked at again in the same way. A failed sync is tried again at the interval, up to four
intervals apart; a stale lock or bisync's "must run --resync" is repaired once
by itself. Errors that mean the service does not accept the saved sign-in any
more put the account in "Sign in again".

When rclone exits by itself the server starts it again, three times in ten
minutes at most. With no accounts and no client the server quits after a
minute.

## The protocol

`headers/private/shared/CloudStorage.h` has the message codes and fields.
Requests go to `application/x-vnd.Haiku-cloud_storage_server`; every reply has
`error` and, for a failure, `message`. `kCloudSubscribe` with a messenger gets
`kCloudStateChanged` with the whole state at every change:

```
hey application/x-vnd.Haiku-cloud_storage_server CSgs      # the state
hey application/x-vnd.Haiku-cloud_storage_server CSsn      # sync all now
```

## Testing

`src/tests/servers/cloud_storage` has `cloud_storage_test`, which airos-ci
runs in every image its smoke test boots (`tools/airos/ci/guest-tests`): BJson
reads rclone's JSON, the rclone package, the server, the preferences and the
menu entry are installed, and rclone runs. Where rclone starts within two
seconds (a real or virtualized processor; an emulated one takes many times
that and would not finish within the test's minute), it goes on: the server
starts rclone and answers, an account on a WebDAV server on the same machine
(`rclone serve webdav`) signs in, lists its folders, syncs a file down, and a
file put into its folder goes up by itself.
`CLOUD_STORAGE_TEST_RCLONE=/path/to/rclone cloud_storage_test` runs it on a
system where nothing is installed yet (the checks of what is installed are
left out).

`CLOUD_STORAGE_DEBUG=1 cloud_storage_server` prints every rclone call and its
answer.

What was tested by hand, on 2026-12-01 in an x86_64 VM (a live session of
the image of 2026-11-30) against a WebDAV server (`rclone serve webdav`) on
the host:

- the panel: adding an account, the folder selection, progress, the problem
  card and its notification, activity, the settings;
- 19 checks of syncing: local and cloud changes, deletions and conflicts in
  both directions, pause, the delete limit and its confirmation, a missing
  and a replaced folder, an unreachable service and its recovery;
- 28 checks of empty sides (added with the fixes of 2026-12-01): a first sync
  with nothing on either side and a file saved right after it, a folder and
  a cloud that lose all their files, with the files put back and with the
  confirmation (odd names, empty directories, a file added meanwhile), back
  to nothing and on from there, no sync without a change afterwards;
- 38 checks of accounts: folders that are refused, a wrong password, a second
  account with unselected folders, download only and upload only, another
  folder, settings, accounts and activity over a restart of the server,
  removal;
- browser sign-in as far as it goes without an account: Dropbox's and
  Google's pages open in Summit from rclone's page on 127.0.0.1, rclone's
  questions (Google's shared client, a client ID) are asked in the window,
  cancelling leaves nothing behind.

On a real account, 2026-12-01: Proton Drive, signed in with a password and a
two-factor code on an x86_64 desktop; four files went up. The account had
never used Proton Drive, which rclone reported as a refused redirect; the
fork's rclone now says to open drive.proton.me once. Its first sync, with
nothing on either side, is what showed that bisync does not go on from
there.

Not tested: a completed sign-in to a real Dropbox, Google, Microsoft, Box,
pCloud, MEGA or Apple account, and with it those services' own behaviour
(their storage figures, their two-factor questions); arm64 and
riscv64 at run time (the server, the preferences and rclone are built for
them; the image test above runs on arm64 as far as an emulated processor
lets it); an installed system rather than a live session.
