# Team restrictions: `restrict_team()`

air/OS lets a team give things up for the rest of its life, in the spirit of
OpenBSD's `pledge()` and `unveil()`. A program that runs untrusted content (a
browser's web process, a media decoder, a document viewer) loads what it needs
and then restricts itself, so that a compromise of that program reaches less
than "everything the user can do". Haiku has no such call and no access
control on ports: any team may write any port, clone any area marked
cloneable, debug or signal any other team of the same user, and on Haiku every
program runs as the same user.

Header: `<team_restrictions.h>` (in `headers/os/kernel`), functions in
libroot. Kernel: `src/system/kernel/team_restrictions.cpp` (the set, its
inheritance, the checks), the file system part in `fs/vfs.cpp`, ports in
`port.cpp`. Test: `src/tests/system/kernel/team_restrictions_test.cpp`, run by
airos-ci in every image it boots (`tools/airos/ci/guest-tests`). Asked for by
Summit's sandbox work (airos-works/summit#523, plan in summit#453; kernel
issue airos-works/haiku#348).

## The call

```c
#include <team_restrictions.h>

static const team_restricted_path paths[] = {
	{ "/boot/system/lib",        B_TEAM_RESTRICT_PATH_READ },
	{ "/boot/system/data/fonts", B_TEAM_RESTRICT_PATH_READ },
	{ "/tmp/myapp",              B_TEAM_RESTRICT_PATH_READ
	                             | B_TEAM_RESTRICT_PATH_WRITE },
	{ "/dev/null",               B_TEAM_RESTRICT_PATH_READ
	                             | B_TEAM_RESTRICT_PATH_WRITE },
};
team_id servers[] = { appServerTeam, registrarTeam };

team_restrictions restrictions = {};
restrictions.flags = B_TEAM_RESTRICT_ALL;
restrictions.paths = paths;
restrictions.path_count = 4;
restrictions.teams = servers;
restrictions.team_count = 2;
status_t status = restrict_team(&restrictions);

uint32 flags;
get_team_restrictions(someTeam, &flags);	// what a team gave up
```

- **One way.** A later call can add flags and narrow the lists, never widen
  them: a path must already be reachable with the access asked for, a team
  must already be listed (or be the team's parent). `paths == NULL` or
  `teams == NULL` keeps the list set before. Widening fails with
  `B_NOT_ALLOWED`.
- **Only the team itself.** There is no team argument: nobody can restrict, or
  unrestrict, another team.
- **Inherited.** Teams a restricted team creates (`fork()`, `load_image()`,
  when it may still do so) start with its restrictions; their "parent" for
  ports and areas is the team that created them. `exec()` keeps them.
- **Already open stays open.** File descriptors, sockets, ports and areas the
  team has keep working; the restrictions are about reaching new things.
- **Feature test.** Stock Haiku and older air/OS have no such call: programs
  that must run there look `restrict_team` up with `dlsym(RTLD_DEFAULT, ...)`
  and go on without it.

## What a restricted team gives up

| Flag | Refused (error) |
| --- | --- |
| `B_TEAM_RESTRICT_FILES` | open, create, remove, rename, link, symlink, `mkdir`, `rmdir`, `stat`, `access`, `readlink`, `chdir`, attributes and `write_stat` of nodes outside `paths` (`EACCES`); `mount`, `unmount`, `chroot`, indices, queries, changing a volume's info, other teams' FD lists (`EPERM`) |
| `B_TEAM_RESTRICT_LOAD_IMAGE` | `load_image()`, so also `posix_spawn()` (`EPERM`) |
| `B_TEAM_RESTRICT_EXEC` | `exec*()` |
| `B_TEAM_RESTRICT_FORK` | `fork()` |
| `B_TEAM_RESTRICT_SOCKETS` | `socket()`; `socketpair()` and sockets the team has still work |
| `B_TEAM_RESTRICT_PORTS` | writing ports, `send_data()` and kernel notifications (node monitor, live queries, system and disk watching, `load_image()`'s error port) to teams other than itself, its parent and `teams`; reading, closing, deleting and giving away ports it neither owns nor made; the syslog daemon and the registrar's messaging service registrations |
| `B_TEAM_RESTRICT_AREAS` | `clone_area()` of and `transfer_area()` to teams other than itself, its parent and `teams` |
| `B_TEAM_RESTRICT_DEBUG` | installing a debugger for another team, removing one, the default debugger |
| `B_TEAM_RESTRICT_SIGNALS` | signals (`kill()`, `send_signal()`), `kill_team()`, and kill, suspend, resume, priority and affinity of threads of teams other than itself and the teams it created; signals to process groups |

`B_TEAM_RESTRICT_ALL` is all of them. `B_TEAM_RESTRICT_LOG_DENIALS` is not a
restriction: with it the kernel writes every refusal to the system log, with
the path for files and the name of the port for ports (`team_restrictions:
team 812 (WebProcess), thread 812: refused read of
/boot/home/config/settings/x (3:1234)`). A synchronous `BMessenger` message to
a team out of reach shows as `giving port N to team T`: the reply port is
lent to the receiver before the message is sent. It is how a program finds
out what it still needs.

### Paths

- An entry is a directory (it and everything below it) or a single node (a
  file, a device such as `/dev/null`). Access is `B_TEAM_RESTRICT_PATH_READ`
  (open for reading, list, read links and attributes, `stat`) and/or
  `B_TEAM_RESTRICT_PATH_WRITE` (open for writing or truncating, create,
  remove, rename, change attributes and stat data). Creating or removing an
  entry needs write access to its directory; renaming, to both.
- The directories above an entry can be looked up and `stat()`ed (as
  `unveil()` allows), not listed or opened.
- Entries are resolved when the call is made and kept as nodes (device and
  inode), not as path strings: a check walks from the node the operation is
  about up through `..` (crossing mount points the way `..` does) and looks for
  a listed directory. Symbolic links and `..` cannot lead out, because the check
  is made on the node the operation really uses, in the same call. A path that
  does not exist when the call is made is skipped.
- Path name translation (`_kern_normalize_path()`, `entry_ref` to path) and the
  node monitor are not restricted: they tell names and changes, not contents.

### Ports and areas

A team with `B_TEAM_RESTRICT_PORTS` still talks to its parent and to the teams
it listed, without limit: listing a server (`app_server`, the registrar, the
media server) gives the team all of that server's ports. Ports are not
capabilities on Haiku, so this is per team, not per port. A port the team made stays its own after it gave it away:
`BMessenger::SendMessage()` with a reply lends its reply port to the receiver
until the reply has been read, and then takes it back. A server that
restarts gets a new team ID and is out of reach until the restricted team is
started again. The team's "parent" is the one when it first restricted itself
(or, for an inherited set, the team that created it); it is kept when the
parent dies and the team is handed to the kernel team.

## Not covered

- Calls on descriptors the team already has: `ioctl()` on an open device, reads
  and writes, `connect()` on a socket it has.
- The system calls of drivers' `generic_syscall()` interface, system
  information calls (`get_team_info()` of other teams, `get_next_area_info()`,
  `get_port_info()`), `find_port()`, semaphores of other teams.
- Memory or CPU limits (`setrlimit()` exists for some).
- Users: a restricted team keeps its user and group. Device nodes that are
  not on its list stay closed to it whatever their mode; for programs that
  run under their own accounts, devfs also checks node modes
  (`docs/airos/DEVICE-PERMISSIONS.md`).
- The checks sit in the `_user_*` functions and the VFS, not in a table in
  the system call dispatcher: x86_64 enters most calls from assembly through
  `kSyscallInfos[]` directly.

## Cost

A team without restrictions pays one load of `Team::restriction_flags` in each
checked call. A restricted team pays, per path operation, a walk up the
directories through the entry cache (a few lookups) and a linear search of its
list (tens of entries).

## Using it from a program

1. Do everything that needs more first: connect to the servers you need
   (`BApplication` connects to the registrar and app_server, the Media Kit to
   the media server and media_addon_server), load libraries and add-ons you
   know you will use, open devices.
2. Find the teams to list from what you already talk to:
   `get_port_info(port, &info); info.team`, or `get_team_info()` for your
   parent.
3. List read-only what may still be loaded later (`/boot/system/lib`,
   `/boot/system/add-ons`, fonts, data files) and write access only where the
   program must write.
4. Run with `B_TEAM_RESTRICT_LOG_DENIALS` and read `/var/log/syslog` to see
   what is still refused; drop the flag when done.
