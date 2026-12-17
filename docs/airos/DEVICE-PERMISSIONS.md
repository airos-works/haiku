# Device node permissions

Haiku's device file system (`/dev`) shows an owner and a mode for every
node, but device nodes had no access control: the modes were never checked.
That did not matter while every program ran as the same user. air/OS now runs
some programs under their own unprivileged accounts (Summit's web processes,
airos-works/summit#522), so devfs enforces node permissions like other file
systems do.

Code: `src/system/kernel/device_manager/devfs.cpp`. Test:
`src/tests/system/kernel/device_permissions_test.cpp`, run by airos-ci in every
image it boots (`tools/airos/ci/guest-tests`).

## What is checked

- `open()` of a device needs read, write or both, as the open mode asks;
  `opendir()` needs read; `access()` answers from the node's mode.
- `mkdir()` in `/dev` needs write permission on the directory (directories are
  root's, mode 755).
- `chmod()`, `chown()` and changing a node's times follow the usual rules
  (`check_write_stat_permissions()`): only root or the owner may change the
  mode, only root may give a node away.
- Root may do all of this, as on every other file system.

Descriptors that are already open keep working; `ioctl()`, `read()` and
`write()` on them are not checked again.

## Owners and default modes

Every node belongs to root (user and group 0). Drivers publish their nodes
when a directory is first looked up, which can happen from any team, so the
owner is not taken from the team that caused the publication.

A device node starts with mode 600 (root only) when its path under `/dev`
starts with one of:

| Path | What it gives |
|---|---|
| `disk` | disks and partitions, with every user's files |
| `mem`, `misc/mem`, `misc/poke` | physical memory and I/O ports |
| `misc/nvmm` | the virtual machine monitor |
| `audio`, `midi`, `dvb` | sound cards (including microphones), MIDI and TV capture |
| `input` | keyboards, mice, touchpads, tablets |
| `bus` | raw USB (cameras, security keys, anything plugged in) |
| `bluetooth`, `net`, `ports` | radios, network interfaces, serial ports |
| `acpi`, `power`, `console` | firmware, power buttons and the kernel console |

Every other device starts with mode 666: terminals (`tt`, `pt`, `ptmx`,
`tty`), `null`, `zero`, `full`, `random`, `urandom`, `dprintf`, graphics and
DRM devices, hardware video decoders and the rest of `misc`. Programs that run
as unprivileged users need these, and the servers that own sound, input and
networking run as root.

Root can change a node's mode or owner with `chmod()` and `chown()` (for
example in a boot script); the change lasts until the node is published again.

`grantpt()` still gives a pseudo terminal to the user who opened it: the pty
driver calls `devfs_set_node_owner()` (in `<fs/devfs.h>`), which sets a node's
owner and mode without checking the calling team's rights on the node.

## Limits

- The list is by path: a new driver that publishes raw hardware under another
  path is open to every user until it is added here.
- Mode 666 devices are only as safe as their drivers' `ioctl()` handling.
  Graphics drivers in particular accept requests from every user.
- Programs that need less than "every device that is not root-only" should
  also restrict themselves with `restrict_team()`
  (`docs/airos/TEAM-RESTRICTIONS.md`), which limits a team to the devices it
  lists.
