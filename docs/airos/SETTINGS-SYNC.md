# Settings Sync

Settings Sync keeps the accounts and settings of applications the same on all
of a user's computers. On a new computer the user signs in to their cloud
storage in Cloud Storage, turns on **Settings Sync** with the passphrase they
chose on the first one, and the mail accounts, calendars, browser, chat
sign-ins and the rest arrive without being set up again.

It is part of [Cloud Storage](CLOUD-STORAGE.md): `cloud_storage_server` does
the work, and the Cloud Storage preferences have its controls (the **Settings
Sync** check box below the accounts, whose dialog turns it on and lists the
applications, and a page of its own under air/OS Mobile).

## What it syncs

Each application's part is an *item*, described by a JSON file in
`data/settings_sync` (see [Items](#items)). The system comes with:

| Item | What comes over | Notes |
| --- | --- | --- |
| **Summit** | Preferences, bookmarks, history, site settings, form history, the spelling dictionary, content blocker and Safe Browsing settings, the extensions (their packages and catalog) with their settings and storage; for every profile | Window positions, updates, MCP and web app settings stay on each computer (`keep_local`). |
| **Telegram** | The signed-in accounts (`tdata`) and Telegram's settings | *Seed*: given only to a computer that has no Telegram account yet; after that each computer's session is its own (Telegram's sessions are per device). |
| **MSGA** | The Slack workspaces signed in to, MSGA's settings, and its keys in the key store | The window and when each conversation was last opened stay on each computer (`keep_local`). |
| **Amp** | Library folders, artwork sources with their keys | The player's window, volume and label printer stay on each computer. |
| **Network shares** | The SMB shares of the mount_server, with their passwords | Through the mount_server's messages, not its files. |
| **Proton VPN** | The account's name, the protocol, kill switch, features, pinned servers | Proton gives each computer a sign-in of its own: the sign-in screen has the name filled in and asks for the password. |
| **Mail**, **airCal** | Their accounts | Their packages bring the items; the applications export and import their accounts themselves. |

An item can be turned off on one computer: its settings then neither go out
from it nor come to it.

## How it works

The settings are kept in the hidden folder `.airos-settings-sync` of the
chosen account, encrypted with rclone's `crypt` (the remote
`airos-settings-sync`; file names are encrypted too). The passphrase is the
key: the server keeps it, obscured, in its `rclone.conf` like the accounts'
tokens, and a wrong one is told apart by the file `check`, which then cannot
be read. The account's own sync leaves the folder alone (a filter rule, and
the Folders tab does not show it).

```
.airos-settings-sync/
	check									"air/OS settings sync"
	devices/<device id>						each computer's name
	items/<item>/<hash>_<device id>_<time>.bundle
```

A *bundle* is a flattened BMessage with the item's files (path, contents,
permissions, attributes) and keys of the key store. Its hash covers the
contents and nothing else, so the same settings on two computers have the same
hash. The name carries the hash, the computer it came from and when the
settings changed there, so a listing is enough to decide.

The server's settings sync thread looks at the items every minute (only those
whose files changed are read again; those of a running application at most
every 10 minutes, and as it quits, as Summit changes its history all along),
and at the cloud at the interval of **Check cloud for changes** (hourly when
that is Manually) and on **Sync now**. A cloud it cannot reach is tried again
after 5, 15, 30 and then 60 minutes, not every few minutes: a provider that
limits requests (Proton) counts each try against the limit.
For each item it compares three hashes: this computer's settings, the newest
bundle in the cloud, and the settings both had at the last sync:

- The same here and in the cloud: nothing to do.
- Changed here only: uploaded. Changed in the cloud only: downloaded and put
  in place.
- Changed on both: the newer change wins; the settings it replaces here are
  kept as a backup.
- The first time a computer syncs an item it has settings of too, the choice
  made when turning Settings Sync on decides: **Use the ones in the cloud**
  (the default) or **Keep this computer's**.
- An application that is no longer set up on a computer (signed out, its
  settings removed) does not take its settings away from the other computers.
  It gets them again when they change elsewhere, or at once when its item is
  turned off and on again: an item turned on syncs as on a new computer.
- Files keep their bytes (packages, databases); for the hash, JSON files leave
  out their white space.

Settings are only put in place while their application is not running. When
it runs, they wait (the panel says so) and are put in place when it quits;
**Apply now** quits it, puts them in place and starts it again. A JSON file
the application writes again as it quits, unchanged, is no change.

When settings come from another computer, a notification says so. The last
three versions an item had here before others replaced them are in
`~/config/settings/CloudStorage/settings-sync/backups/<item>/`.

### The key store

Items with keys (MSGA, network shares) read and write the key store. The key
store asks the user once per keyring whether `cloud_storage_server` may do
so; when that is refused, the item says so until **Sync now** asks again. An
item whose application is not used on a computer does not touch the key store
there.

## Items

An item is a JSON file in `data/settings_sync` of the system, of the
non-packaged folder or of the user (`~/config/data/settings_sync`); one in a
later folder replaces one with the same `id`. An application's package brings
its own.

```json
{
	"id": "amp",
	"name": "Amp",
	"description": "Library folders and artwork sources (with their keys)",
	"signature": "application/x-vnd.Amp",
	"files": [ "Amp/settings.json" ],
	"keep_local": { "Amp/settings.json": [ "ui", "labels", "scannerVersion" ] }
}
```

| Field | |
| --- | --- |
| `id` | A file name: the item's folder in the cloud. |
| `name`, `description` | What the panel shows. |
| `signature` | The application. Settings are not put in place while it runs. |
| `running` | Other applications that may not run either. |
| `runs_always` | `true`: put the settings in place while the application runs (it watches them itself). |
| `policy` | `sync` (the default) or `seed`: given only to computers that have none. |
| `base` | `settings` (`~/config/settings`, the default) or `home`. |
| `files` | Globs relative to the base: `*` within a folder, `**` any depth. |
| `exclude` | Globs of files to leave out. |
| `present` | Files that show the application is set up here. Without them, any file of the item does. |
| `keep_local` | JSON files whose listed top-level keys stay as they are on each computer. JSON files are compared without white space. |
| `keys` | Keys of the key store: `{ "keyring": "", "identifier": "msga/*", "secondary": "msga" }` (`""` is the master keyring; globs). |
| `exporter` | `true`: the application exports and imports its settings itself (below); `files` are then the ones whose change calls for a new export. |
| `handler` | A part of the system asked through its own messages: `network_shares`. |

### Exporters

An application whose settings are not plain files (a database, sync state
mixed with accounts) exports them itself. The server launches it with
`--settings-sync-export DIR` or `--settings-sync-import DIR`; a running
instance gets them as `B_ARGV_RECEIVED`. It writes its settings as files below
`DIR` (or reads the ones there), then writes `DIR/.result`: `ok`, or a line
about what went wrong. Launched for this alone, it shows no window and quits
when done.

Exports must be the same bytes for the same settings on any computer (sorted,
no times, no paths or ids of the computer, no sync state), or every computer
would see a change. Import merges: what is new comes in, and an account is
removed only when it went away on another computer.

The server asks for an export when one of `files` changed, or once when a
`present` file appears (Mail lists its database there, and a small file it
touches when its accounts change in `files`). It never starts an application
none of whose files are on the computer just to export: there is nothing to
export. An import on a new computer does start it. When the merged result
differs from what came (an account added here as well), it goes out with a
pass a few seconds later. **Sync now** asks every application again.

### Limits

- An item is at most 20000 files and 256 MiB.
- Tracker's attributes (`_trk/*`) are not carried.
- The computers' clocks decide between two changes of the same item.

## Files

In `~/config/settings/CloudStorage/settings-sync/`:

| File | |
| --- | --- |
| `settings` | A flattened BMessage: whether it is on, the account, this computer's id and name, and each item's state (the hashes of the last sync, whether it is turned off here). |
| `pending/<item>` | Settings that wait for their application to quit. |
| `backups/<item>/` | The last three versions replaced by others. |
| `exchange/<item>/` | What an exporter wrote or reads. |
| `transfer/` | Bundles on their way up or down. |

## The protocol

To `cloud_storage_server` (`headers/private/shared/CloudStorage.h`):

| Request | |
| --- | --- |
| `kCloudSetSettingsSync` (`'CSys'`) | `enabled` with `account`, `passphrase`, `prefer` to turn it on (the reply comes when the cloud has answered; a wrong passphrase is `B_PERMISSION_DENIED`), `enabled` false to turn it off; `device_name`; `item` with `item_enabled`. |
| `kCloudSettingsSyncNow` (`'CSyn'`) | Syncs now. |
| `kCloudSettingsSyncApply` (`'CSya'`) | `item`: quits its applications, puts the waiting settings in place, starts them again. |
| `kCloudSettingsSyncProbe` (`'CSyp'`) | `account`: whether it has settings of other computers (`exists`). The panel asks when an account is added. |

The state (`kCloudGetState` and its notifications) has a `settings_sync`
message with the state, the computers and one `item` message per item.

## Testing

`SETTINGS_SYNC_DEBUG=1` in the server's environment logs what the sync
thread decides for each item to standard error.

Two QEMU guests with the same WebDAV account (rclone's own WebDAV server on
the host) cover it: turning on with a new and an existing account, a wrong
passphrase, changes in both directions, changes on both sides, settings
waiting for a running application, **Apply now**, an application signed out
on one computer, and the key store prompts.
