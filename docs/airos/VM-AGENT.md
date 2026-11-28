# Clipboard and file sharing in a virtual machine

When air/OS runs in a virtual machine, `vm_agent` shares the clipboard with the
host, and files: copy on one side, paste on the other. Since branch
`vm-clipboard` (2026-11-29, haiku#241).

| Host | Text | Pictures | Files to air/OS | Files to the host |
| --- | --- | --- | --- | --- |
| A SPICE client: virt-manager, virt-viewer / remote-viewer, GNOME Boxes (spice-gtk) | both ways | both ways | copy on the host, Paste in Tracker; or drop onto the window (lands on the Desktop) | no (SPICE has no way) |
| UTM (SPICE) | both ways | both ways | as far as UTM's viewer sends them | no |
| QEMU's own window or VNC server (`qemu-vdagent`) | both ways | no (QEMU passes text only) | no | no |
| VMware Workstation, Fusion, Player | both ways, when the pointer crosses the window's edge | no | no | no |

Copying in air/OS is the usual Command+C anywhere; the host gets it when it
asks (SPICE, QEMU) or when the pointer leaves the window (VMware). What the
host copies is on air/OS's clipboard at once (SPICE, QEMU) or when the
pointer comes into the window (VMware).

## Setting up the virtual machine

### QEMU, libvirt, virt-manager

The agent talks over a VirtIO serial port named `com.redhat.spice.0`.

With SPICE (a viewer such as virt-viewer or virt-manager's console):

```
-spice port=5930,addr=127.0.0.1,disable-ticketing=on
-device virtio-serial-pci
-chardev spicevmc,id=vdagent,name=vdagent
-device virtserialport,chardev=vdagent,name=com.redhat.spice.0
-chardev spiceport,id=webdav,name=org.spice-space.webdav.0
-device virtserialport,chardev=webdav,name=org.spice-space.webdav.0
```

The second port is the WebDAV channel that copied files travel over; without
it text and pictures still work. virt-manager adds the agent channel as
*Add Hardware ▸ Channel ▸ com.redhat.spice.0 (spicevmc)*, and the WebDAV one
as *Channel ▸ org.spice-space.webdav.0 (spiceport)*.

With QEMU's own window (`-display gtk`) or its VNC server, QEMU itself is the
agent's other end:

```
-device virtio-serial-pci
-chardev qemu-vdagent,id=vdagent,clipboard=on
-device virtserialport,chardev=vdagent,name=com.redhat.spice.0
```

A VNC viewer shares the clipboard only if it has VNC's extended clipboard
(TigerVNC does).

### VMware

Nothing to set up: vm_agent uses VMware's "backdoor" I/O port the way VMware
Tools' legacy copy and paste does, which Workstation, Fusion and Player keep
for guests without the newer protocol. (Not tried on VMware yet: see
*Tested*.) Copy and paste must not be turned off in the
machine's *Guest Isolation* settings (`isolation.tools.copy.disable` and
`isolation.tools.paste.disable` not `TRUE` in the `.vmx` file). Files are not
shared: VMware's file copy needs its newer protocol and a file server inside
the guest that air/OS does not have; a network share does the job.

## How it is built

```
src/add-ons/kernel/drivers/misc/virtio_console/   the VirtIO serial driver
headers/private/drivers/virtio_console_driver.h   its devices and ioctls
src/servers/vm_agent/                             vm_agent
headers/private/tracker/PromisedFiles.h           files on the clipboard that don't exist yet
src/kits/tracker/FSClipboard.cpp                  Tracker's Paste of promised files
src/tests/servers/vm_agent/cliptool.cpp           the clipboard from a shell, for tests
tools/vm-agent/                                   the tests, from the host (README.md)
```

- **virtio_console** drives a VirtIO serial device in its multiport form (what
  QEMU's `virtio-serial-pci` is) and publishes each port under its name, as
  `/dev/misc/virtio_ports/com.redhat.spice.0`. A port is a byte stream. Opening
  it tells the host a program listens (QEMU's agent then says hello); the host
  connecting and going away is `VIRTIO_PORT_GET_HOST_CONNECTED` /
  `VIRTIO_PORT_WAIT_HOST_CONNECTED`. The host announces the ports after the
  driver said it is ready, so they are published from a worker thread, the
  unnamed ones as `port<n>` after 0.2 s. Up to 16 ports (QEMU numbers them
  from 1 as they are added), 32 receive buffers of 4 KiB each, writes of up
  to 64 KiB at a time.
- The device is a PCI "communications, other" device, found on demand: the
  device manager now probes such devices (only `busses/virtio`) when
  `/dev/misc` is looked at, which `vm_agent` does. The VirtIO bus manager
  allows 64 queues instead of 8 (a multiport device has two per port and two
  for control).
- **vm_agent** starts with the desktop (`data/launch/user`, job `vm-agent`)
  and quits at once outside a virtual machine: on x86 when the processor
  reports no hypervisor, otherwise when no agent port shows up within 3 s.
  - `SpiceAgent` speaks SPICE's agent protocol ("vdagent", spice-protocol's
    `vd_agent.h`): messages in chunks of at most 2 KiB. It announces clipboard
    by demand, selections, LF line ends and no release on re-grab; not the grab
    serial. Haiku's clipboard holds the data itself, so a grab by the host is
    answered with requests for everything vm_agent uses (files, then text,
    then a picture) and the clipboard is set when they have arrived, marked
    `vm_agent:from-host` so that it is not sent back. A copy in air/OS is
    announced to the host with the types it can give (text; PNG when there is
    an `image/bitmap` or `image/png`), and given when asked.
  - Pictures arrive as their own type (`image/png`, ...) and as an archived
    `BBitmap` (`image/bitmap`), as Haiku's apps paste them; they leave as PNG.
  - Files dropped onto the viewer's window (`VD_AGENT_FILE_XFER_*`) are
    written to the Desktop under a free name, with a notification.
  - Files copied on the host (`VD_AGENT_CLIPBOARD_FILE_LIST`: paths on the
    viewer's WebDAV server) go on the clipboard as promised files with their
    names as text. Nothing is fetched until Tracker's Paste asks; then
    `WebDAVChannel` lists folders (PROPFIND) and fetches files (GET) over the
    `org.spice-space.webdav.0` port, where each HTTP connection is a numbered
    stream (an int64 client, a uint16 size, the bytes). A progress
    notification shows a long copy.
  - `VMwareAgent` (x86 only, when CPUID says `VMwareVMware`) polls where the
    host thinks the pointer is every 0.1 s, as VMware Tools' legacy copy and
    paste does: when it comes in, the host's text is fetched (lengths up to
    65436 bytes, four bytes per call); when it leaves, the guest's text is
    handed over.
- **Promised files** (`PromisedFiles.h`): a program puts names and a
  messenger on the clipboard instead of entry_refs; Tracker's Paste (also on
  the Desktop) sends `B_PROMISED_FILES_PASTE` with the folder and the
  clipboard's token, and the program writes the files there itself. Paste
  is enabled for them like for copied files; Paste as link is not.

## Tested

2026-11-29, x86_64, QEMU 10.2 with KVM, the 28 November CI image with this
branch's kernel, bus manager, driver, vm_agent, libtracker and HVIF translator
swapped in:

- `tools/vm-agent/vm_agent_test.py` (the host's side of the protocol from
  Python, both ports on sockets): 18 checks, text and pictures both ways, no
  echo, a 300 KiB drop, promised host files (a folder with a 2 MiB file, an
  accented name, chunked and plain PROPFIND replies) pasted twice.
- `tools/vm-agent/spice_gtk_test.py`: the real thing: spice-gtk 0.42 and
  phodav 3.0 (Ubuntu's packages) against QEMU's SPICE server, the host's
  clipboard under Xvfb driven with xclip: text both ways, pictures both
  ways, a 1 MiB drop through `spice_main_channel_file_copy_async`, and files
  copied as `text/uri-list` pasted intact. 9 checks.
- `tools/vm-agent/vnc_clipboard_test.py`: `qemu-vdagent` through QEMU's VNC
  server: text both ways.
- Tracker: with host files on the clipboard, Command+V on the Desktop
  (QMP keys) fetched a folder and a 5 MB file.
- arm64: the 28 November arm64 CI image with this branch's files, in QEMU
  (`virt`, Cortex-A72 emulated): the ports were published, the agent
  answered the host's hello and grab, a dropped file was written, and
  Command+V on the Desktop fetched a folder and a file over WebDAV.
- VMware was not available to test: the backdoor protocol follows
  open-vm-tools' `copyPasteCompat.c` and `pointer.cpp`.

## Traps found on the way

- Since `a16c3f678e` (PNG data in icon attributes) the HVIF translator took
  every PNG up to 256 KiB, with a better quality than the PNG translator, and
  drew it as a 64 × 64 icon: any `BTranslationUtils::GetBitmap()` of a small
  PNG got that. It now takes only data that starts with HVIF's magic.
- A spice-gtk or QEMU host announces `CLIPBOARD_GRAB_SERIAL`; a grab carries
  the serial only when the guest announces it as well.
- `BTranslationUtils::GetBitmapFile()` returns NULL without a `BApplication`,
  and a `BBitmapStream` needs the app_server: cliptool makes a `BApplication`.
