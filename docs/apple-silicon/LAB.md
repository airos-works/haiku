# The Apple Silicon lab

One M1 iMac, driven without anyone at it.

	build server (airos-build)      builds, runs tools/lab.sh
	   | ssh
	Raspberry Pi 4 (192.168.1.144)  next to the Mac, runs the m1n1 tools
	   | USB (A on the Pi, C on the Mac's Thunderbolt port by the power plug)
	M1 iMac                         also: Fedora Asahi Remix (192.168.1.100),
	                                a USB stick on the other port
	smart plug "Lab Power"          the reset button

- **Fedora** is installed next to macOS. It shows the hardware working, it
  builds m1n1 (which needs Rust), and it writes the USB stick.
- **m1n1 stage 2** on the Mac is our build: it waits 5 seconds for a host on
  USB at every start. If the Pi's catcher has the port open, m1n1 stays in
  proxy mode; otherwise Fedora starts.
- **The plug**: the Mac restarts by itself when power returns ("Start up
  automatically after a power failure", set once in macOS), if it was running
  when power went. **Never shut the Mac down**, from no system: a Mac that
  was switched off stays off when power returns, and then somebody has to
  press its button. This is known, not assumed: on 2026-12-01 air/OS
  switched it off once (`shutdown`, to see that power off works: 25 W to
  0.0 W), the plug was cycled, and three minutes later the Mac still took
  0.0 W. Under air/OS use `shutdown -r` only; `lab.sh tofedora` does.

The lab's files are in `/mnt/HaikuWork/m1imac` on the build server:
`tools/lab.sh` (its header lists the commands), `tools/pi/` (what runs on the
Pi), `state/` (addresses, reference dumps of the device tree and of Linux'
view of the hardware).

## The loop

	jam -q haiku_loader.efi airos-apple-boot-archive   # in m1imac/build
	tools/lab.sh run        # bundle, reset the Mac, run as a hypervisor guest
	tools/lab.sh log 'xhci|PANIC'     # the guest's serial output
	tools/lab.sh sh 'listusb'         # a command in the guest's shell
	tools/lab.sh shot                 # the screen, read through the hypervisor
	tools/lab.sh native               # the same bundle without the hypervisor

A run takes about a minute to the desktop. `lab.sh stick` writes a new image
to the USB stick (through Fedora, two minutes); `lab.sh fedora` brings Fedora
back.

A native run has no console: the serial port needs special hardware to reach,
memory is cleared at restart, and there is no camera on the screen. With the
lab image it has the network instead (next section). Without it, what the
run did is in the syslog on the stick: copy the stick back through Fedora and
read it with `bfs_shell`.

## The native install, over the network

The lab image joins the lab's Wi-Fi network at boot and runs `mcp_server`
(the on-device control server, port 7780, `docs/airos/MCP.md`) with a token
the lab knows. Started by itself from the SSD, the Mac is then driven like
the other lab machines:

	tools/lab.sh overlay    # once, and when the network or the token changes
	jam -q @minimum-apple build
	tools/lab.sh stick && tools/lab.sh ssd     # write stick and SSD (through Fedora)
	tools/lab.sh airos      # from Fedora: GRUB entry "airos" once, wait for mcp_server
	tools/lab.sh ash 'listdev'          # a command
	tools/lab.sh alog 'apple_smc'       # the syslog
	tools/lab.sh ashot                  # the screen, as the app_server has it
	tools/lab.sh mcp <tool> '<json>'    # any other tool (mcp list)
	tools/lab.sh tofedora   # shutdown -r: the Mac comes back in Fedora (GRUB's default)

- `lab.sh overlay` runs `tools/apple-silicon/lab-overlay.py`: it makes
  `state/lab-overlay/wireless_networks` (the saved network, as net_server
  reads it at its start from `/boot/system/settings/network/`) from
  `state/wifi-credentials.txt`, and `mcp_server_settings` (a flattened
  BMessage: enabled, the token) from `state/mcp.token`, which it creates.
  All of it is mode 600, the image keeps the modes, and the boot script
  sets them again. The build directory's `UserBuildConfig` names the two
  files (`APPLE_LAB_WIRELESS_NETWORKS`, `APPLE_LAB_MCP_SETTINGS`).
- `tools/airos-mcp.py` (what the `lab.sh` commands call) reads the token from
  the file; it is never on a command line. It finds the Mac by the Wi-Fi
  module's own address and keeps what it found in `state/airos-address`.
- The address: air/OS uses the module's address from the device tree and
  gets a lease of its own. Fedora shows the network a random address
  (NetworkManager; the permanent one is the same module's), so its lease is
  another one. Nothing is asked of the DHCP server.
- One Wi-Fi module, two systems: only one of them is on the network at a
  time. `lab.sh fedora` and `lab.sh airos` wait for the one they start.
- The same works for a hypervisor guest (`lab.sh run`): the serial console
  and the network at once. `lab.sh run` and `lab.sh fresh` restart a running
  air/OS through its `mcp_server` instead of cutting its power.
- A screenshot through `mcp_server` is the desktop as the app_server drew it,
  natively too. `lab.sh shot` reads the frame buffer through the hypervisor.
- No sshd in the minimum image: it has neither OpenSSL nor `grep`/`sed`,
  which the arm64 OpenSSH package needs (libedit too). `mcp_server` runs
  commands and moves files. The full image has sshd (next section).
- The minimum image has no `sed`, `grep`, `tar` or `nc`: filter on the build
  server.

## The full image

`@apple-airos` (README.md, "The full image") is built in a directory of its
own, `/mnt/HaikuWork/m1imac/build-airos`, whose `UserBuildConfig` names a
copy of the inputs airos-ci staged for its arm64 image
(`/mnt/HaikuWork/m1imac/image-inputs`, taken from
`/data2/airos/work/image-arm64` on 2026-12-01; CI makes that directory anew
for every build, so the build reads the copy) and the same lab overlay as
the minimum image's, without `APPLE_LAB_PACKAGES` and
`APPLE_LAB_NET_DRIVERS`: the full image has wpa_supplicant and
`broadcomfmac` itself.

	cd /mnt/HaikuWork/m1imac/build-airos
	jam -q -j16 @apple-airos build
	jam -q -j16 haiku_loader.efi airos-apple-boot-archive
	tools/lab.sh stick build-airos/airos-apple.image    # the Mac is in Fedora
	tools/lab.sh ssd build-airos/airos-apple.image
	LAB_BUILD=/mnt/HaikuWork/m1imac/build-airos tools/lab.sh run   # as a guest
	tools/lab.sh airos                                  # or standalone

- The loader and the boot archive of a guest run have to be this build
  directory's (`LAB_BUILD`): its packages are compressed with zstd, which
  the minimum build's packagefs does not read.
- `APPLE_LAB_SSH_AUTHORIZED_KEYS` names a file of public keys
  (`state/lab-overlay/authorized_keys`, the build server's): the image gets
  it as `~/config/settings/ssh/authorized_keys`, and
  `ssh baron@$(cat state/airos-address)` logs in. At an image's first boot
  the host keys are made about a minute in, after net_server has tried to
  start sshd; the lab boot script starts it then (seen in QEMU: no sshd in
  the first boot without that).
- Everything the minimum image's lab overlay does, it does here too: the
  serial shell, `mcp_server`, the saved network, the SSD's write range, the
  Mac's own Wi-Fi firmware.

First boot on the Mac, as a guest so that there is a console: pass is the
desktop in `lab.sh shot` at 200 %, `lab.sh log 'PANIC|apple_'` without a
panic, the Wi-Fi network joined (`lab.sh ash 'ifconfig'`), `ssh` working,
`lab.sh ash 'ls /boot/system/packages | wc -l'` giving 115 and
`lab.sh alog 'package_daemon.*(fail|problem)'` nothing. Then Summit with a
page from the network, and a video in airTime (decoded and scaled by the
CPU: what it costs is the thing to measure).

### Without the Mac

`tools/apple-silicon/qemu-image-test.sh` boots an image in an arm64 QEMU
(EDK2, a USB stick with an EFI system partition added in front of the
image, 1024x768, port 22 forwarded):

	tools/apple-silicon/qemu-image-test.sh start airos-apple.image \
		objects/haiku/arm64/release/system/boot/efi/haiku_loader.efi <dir>
	ssh -p 22437 baron@127.0.0.1
	tools/apple-silicon/qemu-image-test.sh sh <dir> 'listdev'   # serial shell
	tools/apple-silicon/qemu-image-test.sh shot <dir> desktop
	tools/apple-silicon/qemu-image-test.sh stop <dir>

It shows the image itself (packages, first-boot scripts, the desktop, the
applications) and that the Apple pieces keep still elsewhere. It is not a
Mac: ACPI instead of a device tree, no Apple device at all. A lab image run
there carries the lab's files into the virtual machine; nothing of it
leaves the build server (no network but the forwarded port).

## What only a lab image may contain

The `APPLE_LAB_*` variables (and `APPLE_LAB_IMAGE = 1`) make an image for
one machine in one lab: a build directory that names any of them builds a
lab image (`tools/apple-silicon/UserBuildConfig` says which it builds). An
image for anyone else is built with none of them, the product image that
airos-ci publishes (`APPLE_PRODUCT_IMAGE = 1` there turns any lab variable
into an error), and so has none of this:

| What | Why not |
| --- | --- |
| Apple's Wi-Fi firmware (`APPLE_LAB_WIFI_FIRMWARE`) | it is Apple's; a user's own copy is on their Mac's EFI system partition |
| the saved Wi-Fi network (`APPLE_LAB_WIRELESS_NETWORKS`) | a passphrase |
| `mcp_server` settings (`APPLE_LAB_MCP_SETTINGS`) | `mcp_server` is in every image but off; these switch it on with a token known outside the machine: remote control of the machine for whoever has the image |
| the serial shell (`apple_serial_shell`, `debug_serial`) and the lab boot script | a shell without a password on a wire; a script that runs whatever is left in `/boot/home/run-once.sh` |
| `apple_nvme` settings with `writable true` and a block range (`APPLE_LAB_NVME_SETTINGS`) | the range is that of one disk's partition; without settings the driver finds an install's own partition in the partition table (BFS type, named `airOS`, or holding BFS; [INSTALL.md](INSTALL.md)) and writes nothing else |
| a run-once script (`APPLE_LAB_RUN_ONCE`) | lab only |
| keys that may log in over ssh (`APPLE_LAB_SSH_AUTHORIZED_KEYS`) | a login for whoever holds the lab's key |
| the Bluetooth stack outside the package and the `bcm4377` settings (`APPLE_LAB_BLUETOOTH`) | switches on a driver that has not been run on hardware |
| the `apple_audio` settings (`APPLE_LAB_AUDIO`) | switches on a driver that has not been run on hardware |
| the `apple_dcp` settings (`APPLE_LAB_DCP`) | switches on the panel's backlight driver, which talks to the coprocessor that shows the picture; nobody has looked at the panel while it runs |
| the `apple_agx` settings and `agx_tool` (`APPLE_LAB_AGX`), the driver in the boot archive (`APPLE_BOOT_ARCHIVE_AGX`), a driver that can crash the firmware (`APPLE_LAB_AGX_CRASH_TEST`) | the driver is on in every image; these add the lab's tracing and tools, a driver from outside the system, and the crash test on purpose |

The lab's image files (`build/airos-apple-minimum.image`,
`build-airos/airos-apple.image`, the stick, the SSD's partition) therefore never leave the lab, and nothing under `state/`
is ever committed.

Things to know:

- Nothing may be typed into the guest's serial port before the kernel is up:
  U-Boot reads it too, and any character stops its autoboot ("Hit any key").
  `run bootcmd` from that prompt took another path and crashed U-Boot. Wait
  for the kernel's messages in `lab.sh log`, then use `lab.sh sh`.
- A driver that is in the boot archive but not in the image on the stick
  works, and leaves "failed to normalize path of module image" in the log.
  Write the stick again when the list of boot modules changes.
- The internal disk is the owner's. Linux is the reference for what is on
  it: `sudo dd if=/dev/nvme0n1 bs=4096 skip=... count=... | sha256sum` there
  and `dd if=/dev/disk/nvme/0/raw ...` under air/OS. Compare ranges outside
  the partitions Fedora has mounted (those change while it runs).

## Network drivers, Wi-Fi

- The boot archive can carry network drivers
  (`APPLE_BOOT_ARCHIVE_NET_DRIVERS = broadcomfmac ;` in the build
  directory's `UserBuildConfig`): a driver under work is tried with
  `lab.sh run`, without writing an image. The copy in the installed system
  was seen to take over about ten seconds later, so block that one first, in
  `/boot/system/settings/packages` on the volume that gets mounted:

		Package haiku {
			BlockedEntries {
				add-ons/kernel/drivers/bin/broadcom570x
			}
		}

  (a driver the lab image has outside the package, as `broadcomfmac`, has to
  be left out of the image instead, `APPLE_LAB_NET_DRIVERS`; not tried).
  Which volume that is, `lab.sh log 'Mounted boot'` says; with the PCIe
  bridge in the archive it has been the stick every time so far. Keep stick
  and SSD the same.
- **The Wi-Fi firmware is Apple's.** It is never committed and never in an
  image that leaves the lab. The lab's copy is in `state/wifi-fw/` (five
  files `brcmfmac4378b1-pcie.apple,santorini*`, copied from Fedora's
  `/lib/firmware/vendor/brcm/`); `APPLE_LAB_WIFI_FIRMWARE` names the
  directory and the lab image gets the files in
  `/boot/system/non-packaged/data/firmware/broadcomfmac/apple-bwfm/`.
  `APPLE_LAB_PACKAGES` adds wpa_supplicant (an arm64 package of the ROCK 5
  work), `APPLE_LAB_NET_DRIVERS` the driver.
- A user's own firmware is imported at boot by `apple_firmware_import`
  (next section). An image without `APPLE_LAB_WIFI_FIRMWARE` depends on it
  for its Wi-Fi; the lab's images do not, and so do not show whether it
  works.
- The network's passphrase is in `state/wifi-credentials.txt` (mode 600), in
  the overlay made from it and in the lab images. To join another network
  from the build server without showing a passphrase:

		psk=$(awk -F= '/^psk=/{print $2}' state/wifi-credentials.txt)
		tools/lab.sh sh "ifconfig /dev/net/broadcomfmac/0 join <ssid> $psk"

  The serial shell does not echo, so the log does not get it.
- The minimum image has no `nc`. For a throughput test: `ftpd -D` in the
  guest, a user with a password (`useradd`, `passwd`; the prompt takes the
  password from the serial port: `lab.sh pi 'printf "...\n" > vuart.in'`),
  then `curl` from the build server: a file out, and `-T file
  ftp://<address>//dev/null` in. Remove the user afterwards.
- `APPLE_LAB_RUN_ONCE` puts a script into the image as
  `/boot/home/run-once.sh`: `state/run-once/native-pcie.sh` is the one that
  recorded PCIe, Ethernet and a Wi-Fi scan at a standalone boot. Its output
  is read later from a guest: `mount -t bfs /dev/disk/nvme/0/9 /ssd`.
- Never run `sed -i` (or anything else that replaces the file) on
  `~/m1/log/vuart.log` on the Pi while the catcher runs: it keeps writing to
  the old file, and the console seems dead.

## The firmware importer

`apple_firmware_import` (`src/bin/apple_firmware_import`, in every arm64
image, started at every boot by the job `apple-firmware-import` in
`data/launch/system`) gives a Mac the firmware no image may carry:

1. It reads the device tree (`/dev/bus/fdt/blob`). No tree, or a root node
   that is not "apple,arm-platform": it quits. From the tree it takes
   `/chosen` `asahi,efi-system-partition` (the GUID of the partition with
   `m1n1/boot.bin` and `vendorfw/`) and every `brcm,board-type`
   ("apple,santorini" here).
2. It looks at every disk under `/dev/disk` for a GUID partition table with
   that partition. If none has it, any EFI system partition with the
   archive will do (a copy of `vendorfw/` on a USB stick's).
3. It reads `vendorfw/firmware.tar`, or `firmware.cpio` if there is no tar,
   from the partition's FAT file system. **Nothing is mounted and nothing
   can be written**: the disk is opened for reading, and the partition
   table, FAT (12, 16 and 32, long names, blocks of 512 to 4096 bytes) and
   both archive formats are read by the program itself. (Nothing in air/OS
   gives a program a partition by its GUID, so the table had to be read
   anyway; a mount would also have shown up on the desktop.)
4. From the archive it takes the files of this Mac's board:
   `brcm/brcmfmac*-pcie.apple,<board>[-.]*` into
   `/boot/system/non-packaged/data/firmware/broadcomfmac/apple-bwfm/`
   (where the Wi-Fi driver looks) and `brcm/brcmbt*-apple,<board>-*` into
   `.../firmware/bcm4377/` (the Bluetooth driver's); and, since
   2026-12-02, the light sensor's calibration `apple/aop-als-cal.bin`
   into `.../firmware/apple_aop/` (one per archive: the Mac's own). The
   stamp's version went to 2 with it, so a Mac imported with version 1
   imports once more, the calibration with it, and restarts nothing.
   Since 2026-12-02 (version 3) also the camera modules' calibration
   files, all of them (`apple/isp_*.dat`, six on the lab Mac), into
   `.../firmware/apple_isp/` ("The built-in camera"). Most files of the
   archive are hard links to another file with the same contents, often
   another board's: the archive is indexed first and links are followed.
   A device tree without a board type gets the files of all boards.
5. The files appear under their names only when all of them are written,
   the firmware image last, and what was imported is written down in
   `.../firmware/apple_firmware_import.stamp`. At later boots the program
   compares that with the archive's directory entry (size, time, first
   cluster) and the checksum of `vendorfw/manifest.txt`, sees that the
   files are still there, and quits.
6. If there was no Wi-Fi firmware image before and the driver's interface
   was already up, the interface is taken down and up again: bringing it
   up makes the driver look for its firmware once more, then it scans, and
   the net_server joins the saved network on the first scan result. No
   second boot. A driver that had firmware (a lab image, an archive that
   changed after a macOS update) is left alone and gets the new files at
   its next start: the net_server joins a network by itself only once per
   interface, so a restart would cost a working interface its network.

`apple_firmware_import -v` says what it does; `-n` only lists, `-f` imports
again, `--archive <file>` takes a `firmware.tar` from anywhere, and
`--fdt`, `--disk`, `--wifi`, `--bluetooth`, `--aop`, `--isp`, `--stamp` replace
what it would find by itself (the tests use them). On the lab Mac
(2026-12-02, full image, natively) its first boot logged "installed 5
Wi-Fi and 4 Bluetooth firmware files and the light sensor's calibration
(2088 KiB)"; the file has Linux' SHA-256 (59118c77...).

What the layout is known from: the installer's packaging code
(`asahi_firmware/core.py`, `cpio.py`, `wifi.py`, `bluetooth.py`, MIT; a
copy is in `/mnt/HaikuWork/refs/asahi-installer`). Names in the tar are
`brcm/brcmfmac<chip><rev>-pcie.apple,<board>[-<module>[-<vendor>[-<version>
[-<antenna>]]]].<bin|txt|clm_blob|txcap_blob>`, cut as short as the
contents allow, and `brcm/brcmbt<chip><stepping>-apple,<board>[-<vendor>]
.<bin|ptb>`; the cpio has the same with `vendorfw/` in front, and a link
there is an entry without data that shares the first file's inode.

### What was tested (2026-12-01, without the Mac)

- `src/bin/apple_firmware_import/test/run.sh` on the build host: the
  program itself, built for Linux with the address sanitizer, against disk
  images made with `sfdisk`, `mkfs.vfat` and mtools: GPT with blocks of 512
  and of 4096 bytes, FAT32, FAT16 and FAT12, the archive's clusters in
  pieces, a second EFI system partition without the firmware in front,
  tar and cpio, a second run (nothing to do, nothing touched), a file gone
  missing, a changed archive, a device tree that names another partition,
  one that is no Mac's, a destination that cannot be written. The installed
  files are compared with what went into the archive by checksum. The
  readers also get some 30000 damaged device trees, archives and disks:
  none crashes.
- The same with **this Mac's real files and device tree**
  (`run.sh /mnt/HaikuWork/m1imac/state/wifi-fw`, and `--fdt
  state/ref/fedora-7.2.12.dtb`), and with archives written by the
  installer's own, unchanged packaging code: the five files come out
  byte for byte as the lab has them.
- Inside air/OS, arm64, in QEMU (`test/guest-test.sh`; the rig in
  `/mnt/HaikuWork/tmp/i207/v2` with `-device usb-storage,
  logical_block_size=4096` for the test disk, read-only): the program from
  the image's `haiku` package finds the disk under `/dev/disk`, reads GPT
  and FAT32 from a device with blocks of 4096 bytes, installs into the
  real directories, writes its stamp and its line in the syslog, and does
  nothing the second time (0.6 s, emulated); without `--fdt` (the virtual
  machine has no device tree) it quits at once. The launch daemon's log
  has the job launched in the same second as the first servers and
  "terminated: No error" two seconds later. The disk image had the same
  checksum afterwards.

### What was not, and has to be on the Mac

- The real archive on the real partition (`nvme0n1p7`, through
  `apple_nvme`). List it first:
  `lab.sh fed 'sudo tar tvf /boot/efi/vendorfw/firmware.tar | grep -c .;
  sudo tar tvf /boot/efi/vendorfw/firmware.tar | grep santorini'`
  (where Fedora mounts the partition: `findmnt -S PARTUUID=<the GUID in /chosen>`).
  Expected: the five `brcmfmac4378b1-pcie.apple,santorini*` names of
  `state/wifi-fw`, some as "link to", and `brcmbt4378b1-apple,santorini-*`
  `.bin` and `.ptb`.
- **The restart of the interface** (step 6), and with it "Wi-Fi at the
  first boot": nothing but the Mac has the driver. If the interface stays
  without a network after the import, look at the order in the syslog
  (`bwfm` "failed loadfirmware", the importer's "installed ...",
  "restarted /dev/net/broadcomfmac/0") and try `ifconfig
  /dev/net/broadcomfmac/0 down; ifconfig /dev/net/broadcomfmac/0 up` by
  hand. The importer only restarts an interface that was up before it
  installed the files; one that comes up later finds them. In a lab image
  (which has the firmware) it never restarts anything.
- Whether the launch job is early enough to beat the driver (then there
  is no restart at all).
- A lab image has both the lab's files and the importer: its first boot
  imports the archive's files over the lab's (the same five, if all is
  right; compare `sha256sum` of the directory with `state/wifi-fw`
  afterwards) and restarts nothing.

Steps, with a console (as a guest of the hypervisor, so that a Mac
without Wi-Fi can still be talked to):

	# build directory's UserBuildConfig: comment out APPLE_LAB_WIFI_FIRMWARE
	jam -q haiku_loader.efi airos-apple-boot-archive
	jam -q @minimum-apple build
	tools/lab.sh stick && tools/lab.sh ssd      # the Mac is in Fedora
	tools/lab.sh run
	tools/lab.sh log 'apple_firmware_import|bwfm|broadcomfmac'
	tools/lab.sh sh 'ls -l /boot/system/non-packaged/data/firmware/broadcomfmac/apple-bwfm /boot/system/non-packaged/data/firmware/bcm4377'
	tools/lab.sh sh 'apple_firmware_import -v'       # "nothing to do"
	tools/lab.sh sh 'ifconfig /dev/net/broadcomfmac/0'

Pass: the syslog has "installed 5 Wi-Fi and N Bluetooth firmware files",
the interface has the device tree's address (`local-mac-address`; the
lab's reference dump is in `state/ref`) and joins the saved
network without anyone's help, and Fedora's checksums of the EFI system
partition's files are what they were (`lab.sh fed 'sudo sha256sum
/boot/efi/vendorfw/*'` before and after). Then the same started
standalone (`lab.sh airos`), which only works if the import does.

Known limits: the Wi-Fi driver asks for the firmware image, the regulatory
and the transmit power table by board only
(`brcmfmac4378b1-pcie.apple,santorini.bin`), which is what this Mac's
archive has; a Mac whose archive names them by module or antenna too needs
the longer names tried in `bwfm_loadfirmware()` (`pcie-wifi-plan.md`, 3.3).
A boot volume that cannot be written gets no firmware.

## Bluetooth

`src/add-ons/kernel/drivers/bluetooth/pcie/bcm4377` drives the module's
second PCIe function (`01:00.1`, 14e4:5f69). **It has never run.** It was
written after Linux' `hci_bcm4377.c` (dual licensed, used under the MIT
license; a copy is in `/mnt/HaikuWork/refs/linux-mit`), which is the only
description of the chip's protocol there is; the file's header says how the
chip is started. It is in every arm64 image and does nothing unless
`/boot/home/config/settings/kernel/drivers/bcm4377` says `enable true`
(`trace true` logs every ring entry). A lab image gets that file, the
Bluetooth stack the minimum image lacks (outside the package: `hci`,
`btCoreData`, `bluetooth`, `l2cap`, `libbluetooth.so`, `bluetooth_server`)
and a line in the boot script that starts the server, with
`APPLE_LAB_BLUETOOTH = 1 ;` in the build directory's `UserBuildConfig`.
The image builds that way; nothing of it was started.

It needs the firmware the importer installs
(`brcmbt4378b1-apple,santorini-<vendor>.bin` and `.ptb` in
`.../firmware/bcm4377/`); the lab has no copy of those, so the import has
to work first (or copy the two files from Fedora's
`/lib/firmware/vendor/brcm/` by hand).

### Test plan

As a hypervisor guest first (`lab.sh run`, serial console): a driver that
hangs the boot of a standalone Mac leaves nothing to look at.

	# UserBuildConfig: APPLE_LAB_BLUETOOTH = 1 ;
	jam -q haiku_loader.efi airos-apple-boot-archive
	jam -q @minimum-apple build
	tools/lab.sh stick && tools/lab.sh ssd && tools/lab.sh run
	tools/lab.sh log 'bcm4377|bluetooth|apple dart'

The syslog, in order (each line is a step that worked; the first one
missing is where to look):

| Line | Means |
| --- | --- |
| `BCM4378 at 1:0:1, board "apple,santorini", DMA through an IOMMU` | found, device tree read, the DART's module answers |
| `function level reset` | or "power state reset"; "no way to reset" is a finding |
| `OTP: chip "s=B1 ...", board "... V=u ..."`, `stepping "b1", vendor "u"` | BAR0's windows are right, the OTP is where the reference says |
| `.../brcmbt4378b1-apple,santorini-u.bin, N bytes` | the importer's file was found |
| `bootstage = 0 -> 2` and `firmware has booted` | the chip took the firmware through the DART |
| `rti state = 0 -> 1`, `1 -> 2`, `control ring is ready` | the context was read |
| `all rings created` | ten control messages, each acknowledged within a second |
| `calibration data sent`, `PTB sent` | HCI commands and events work |
| `address xx:xx:xx:xx:xx:xx (from the device tree)` | `local-bd-address` read backwards (`state/ref` has the lab Mac's); or "(the chip's own)" |
| `up: N interrupts on vector V, M things found by looking without one` | N must not be 0 ("no interrupt has arrived": the MSI is dead and the driver polls every 50 ms); M should be small against N |

No "apple dart ... FAULT" line may appear at any point.

Then the stack (`bluetooth_server` logs "looking for radios" at its start;
the lab image starts it from the boot script):

	tools/lab.sh sh 'ls /dev/bluetooth/pcie/bcm4377'
	tools/lab.sh sh 'bt_le scan'          # LE devices nearby
	tools/lab.sh sh 'bt_le inquiry'       # classic devices in pairing mode

Compare the address and the scan with Linux (`lab.sh fed 'bluetoothctl
show; bluetoothctl --timeout 10 scan on'`): the address has to be the
one Linux shows. Pairing a keyboard needs the Bluetooth preferences (not
in the minimum image: a regular image, or the `Bluetooth` preferences
added the way the stack is) and someone to put the keyboard into pairing
mode and type the code; the lab's Keychron K4 pairs with the Cubie that
way (`docs/cubie-a7s`). Pass: it types, and reconnects after `lab.sh run`.
Last: close and open (`bluetooth_server --finish`, start it again): the
function is reset and the chip starts a second time.

### Assumed, not verified

1. **How the function is reset.** Linux calls its PCI core, which tries
   several ways; the driver uses a function level reset if the function
   says it can (Linux' 108 ms between "resetting" and "reset done" fit
   that), else D3hot and back, and puts the base registers back itself.
2. **The reset leaves the chip in boot stage 0** also after the firmware
   ran (a second open). If not: "bootstage is N and not 0".
3. **DMA is coherent** with the CPU caches (the bridge's "dma-coherent" in
   the device tree): rings and buffers are ordinary cached memory with
   barriers. The Wi-Fi driver's rings are uncached, so this is new.
4. **One reader of the stage registers.** The reference reads boot stage
   and RTI status in its interrupt handler and takes the first change;
   this driver has a thread that reads them after an interrupt and, while
   the chip is being started, every 50 ms as well, and waits for the value
   it needs. If reading BAR2 at such times upsets the chip, set the
   interval up (`kBringUpPollInterval`).
5. **The completion rings are polled once a second** when no interrupt
   comes (host memory only, no register is read): a safety net that should
   never find anything.
6. **Sizes told to the firmware** are the reference's (ACL 1032, events
   262, voice 258 bytes; 128 entries; ids and doorbells), not air/OS's
   constants. The voice rings are created, as the reference does, though
   the stack has no voice: what comes in is dropped.
7. **The address** in the device tree is low byte first, as the chip
   takes it: the bytes f0 .. .. .. .. 9c are the address 9c:..:f0 (its
   first three bytes are those of the Wi-Fi address, which is what says
   so).
8. **Calibration**: stepping "b1" or "b3" takes `brcm,taurus-bf-cal-blob`,
   others `brcm,taurus-cal-blob`; a chunk that is refused ends the start,
   as in the reference.
9. **The HCI layer's packets** are what the rings carry: commands, events
   and ACL data without a type byte, an ACL packet no longer than 1032
   bytes.
10. **Quirks the reference tells its stack about** and air/OS's does not
    know: the chip claims LE Coded PHY and MWS transport configuration and
    refuses to use them, and puts flags into reserved bits of the PHY
    fields of LE Extended Advertising Reports. If an LE scan or the
    server's start-up stops at a refused command, this is why.
11. The BCM4387 and BCM4388 of later Macs are in the table with the
    reference's values; nobody here has one.

## I2C

`src/add-ons/kernel/busses/i2c/apple` drives the SoC's I2C controllers
("apple,i2c") in air/OS's I2C framework. **It has never run.** Written after
OpenBSD's `apliic.c` and m1n1's `i2c.c`; it polls, and uses the pins as the
firmware left them. It is in every arm64 image and attaches only if
`/boot/home/config/settings/kernel/drivers/apple_i2c` says `enable true`
(`trace true` logs every transfer). `APPLE_LAB_I2C = 1 ;` in the build
directory's `UserBuildConfig` gives a lab image that file (and the minimum
image the `i2c` tool, which the full image has); or write the file on the
running system and restart.

The enabled controllers of the lab Mac, in the order they get their bus
numbers: `i2c@235010000` (bus 0: the two USB Type-C port controllers at
0x38 and 0x3f), `i2c@235014000` (bus 1: the headphone codec at 0x48),
`i2c@23501c000` (bus 2: nothing in the device tree). Each device tree child
becomes an I2C device node with the attributes `fdt/node`, `fdt/name` and
`fdt/compatible`, which a device's driver matches (`i2c.h`).

### Test steps

As a hypervisor guest first (`lab.sh run`): a driver that stops the boot of
a standalone Mac leaves nothing to look at.

	# UserBuildConfig: APPLE_LAB_I2C = 1 ;
	jam -q @minimum-apple build
	tools/lab.sh stick && tools/lab.sh ssd && tools/lab.sh run
	tools/lab.sh log 'apple_i2c|i2c:'
	tools/lab.sh sh 'ls /dev/bus/i2c/*'
	tools/lab.sh sh 'i2c /dev/bus/i2c/0/bus_raw' 20
	tools/lab.sh sh 'i2c /dev/bus/i2c/1/bus_raw' 20
	tools/lab.sh sh 'i2c /dev/bus/i2c/2/bus_raw' 20

Pass:

- one line per controller: `apple_i2c: i2c@235010000: registers
  0x235010000, revision N, control 0x... -> 0x..., clock divider D (the
  device tree's: 15), status 0x...`, and no panic (an SError here means the
  power domain was not up when the registers were read);
- `apple_i2c: i2c@235010000: device usb-pd@38 at 0x38 (apple,cd321x): No
  error`, the same for `usb-pd@3f` and, on bus 1, `codec@48`
  (`cirrus,cs42l83`);
- the scan of bus 0 prints `38` and `3f` and `--` everywhere else, bus 1
  prints `48`, bus 2 nothing. (The scan reads register 0 of every address:
  each empty address costs the driver's 100 ms only if "no acknowledge"
  does not show as such; a scan that takes 13 s instead of one says so.)
- Linux has the same devices: `lab.sh fed 'ls /sys/bus/i2c/devices'`
  (`0-0038`, `0-003f`, `1-0048`).

If bus 1 answers nothing, its pins may not be muxed by the firmware (bus 0's
are: m1n1 uses it): `apple_pinctrl_select()` of `apple_soc.cpp` applies a
node's "pinctrl-0" and would go into `init_driver()`.

### Assumed, not verified

1. **A transfer is written into the transmit FIFO as a whole** (address
   with the start flag, the bytes, the stop flag or a read command with a
   count) without asking for room, as both references do; nothing says how
   deep the FIFO is. Writes are limited to 72 bytes, reads to 255.
2. **"Transfer ended" (SMSTA bit 27) comes once**, at the stop, also for a
   write followed by a read with a repeated start.
3. **CTL bits 9 and 10 empty the FIFOs** and clear themselves (m1n1 sets
   them before every transfer; so does this driver).
4. **The clock divider**: the firmware's is kept if it set one; else the
   device tree's, as OpenBSD computes it (24 MHz / (16 x 100 kHz), rounded
   up: 15). The log line shows both.
5. **The enable bit** (CTL bit 11) is set for controller revisions from 6
   on, as OpenBSD does; the M1's revision is in the log line.
6. **No acknowledge** shows as SMSTA bit 21 and ends the wait at once.
7. **Power**: the node's power domain is switched on before the first
   register is read, and that is enough (no clock to enable, no reset).
8. **Under the hypervisor** m1n1 talks to the port controllers on bus 0
   only before it starts the guest and after it ends.
9. The controller's interrupt (AIC inputs 627 to 631) is not used.

## Ethernet without a cable (2026-12-05)

The lab Mac's jack (in its power adapter) has never had a cable. The data
path was tried through the chip's own loopbacks instead:

	ssh m1air '~/eth/ether_loopback -m phy -j 9000 -r 3 -t 100000 /dev/net/broadcom570x/0'
	ssh m1air '~/eth/ether_loopback -m mac -r 2 -t 100000 /dev/net/broadcom570x/0'

`ether_loopback` (`src/tests/add-ons/kernel/drivers/ether_loopback`) asks
for `ETHER_LOOPBACK_TEST` (`ether_driver.h`), through the stack when the
stack has the device open, as here. The test is the compat layer's
(`libs/compat/freebsd_network/loopback_test.c`), so any FreeBSD driver can
have it; a driver only switches its loopback on and off
(`SIOCSIFLOOPBACK`; `bge_set_loopback()` in `broadcom570x`):

- **PHY**: MII control register 0x4140 (loopback, 1000 Mbit/s, full
  duplex), the MAC's port mode GMII. **MAC**: the MAC mode's internal
  loopback bit (`BGE_MACMODE_LOOPBACK`). Linux' tg3 self test leaves the
  MAC's out on chips with a CPMU like this one; it worked here anyway.
- The link is forced up for the driver meanwhile (it sends nothing without
  one); the PHY's state machine (`mii_tick`), its link interrupt and the
  stack's media requests see the link as before, so the stack is never
  told of a link, and every received frame goes to the test, none to the
  stack (`ifconfig` counts no received packet).
- **It cannot stay on**: the call switches the loopback on and off itself,
  and the driver ends a mode that is still on after the time the test
  asked for (at most ten minutes, `bge_tick()`) and at `bge_stop()`. Off,
  the MAC's loopback bit is cleared, the PHY reset and given its media
  again (autonegotiation starts over) and the link is down until the PHY
  reports one. Nothing in the settings, nothing at boot.
- The frames: own address to own address, IPv4/TCP (192.0.2.1 to
  192.0.2.2) from 66 bytes on, ether type 0x88b5 below; the payload a
  pattern of the frame's number; with the checksums computed by the chip
  (`CSUM_IP | CSUM_TCP`, as the stack asks for them) or in software, and a
  run with a wrong TCP checksum each way. A frame that comes back is
  compared byte for byte (the TCP checksum 0x0000 against 0xffff, the two
  ways to send that sum, counts as equal).

Results (`run/eth/phy.txt`, `run/eth/mac.txt`), natively, image of master
68b5464223 with the branch's `broadcom570x` from non-packaged (the
packaged one blocked in `/boot/system/settings/packages`):

| | PHY loopback | MAC loopback |
| --- | --- | --- |
| runs | 270 (3 rounds, MTU 1500 and 9000) | 74 (2 rounds, MTU 1500) |
| frames sent, back, different | 1,251,600 / all / 0 | 414,000 / all / 0 |
| sizes | 60, 61, 64, 66, 67, 128, 256, 512, 1000, 1513, 1514; 4096, 8000, 9013, 9014 at MTU 9000 | to 1514 |
| receive checksums | IPv4 good on every IP frame; TCP "good" on every good frame, on none with a wrong sum | the same |
| 1514 bytes, 100,000 frames, 64 on the way | 81,000 frames/s, 981 Mbit/s (line rate: 81,274) | 80,900 frames/s, 980 Mbit/s |
| 9014 bytes | 8,474 frames/s, 611 Mbit/s | - |

- The PHY in its loopback: BMCR 0x4140, BMSR 0x794d (link up), and one
  link-change interrupt per run (the PHY's link coming up), counted by
  `bge_link_upd()`: the link interrupt reaches the driver. After it:
  BMCR 0x1000, ANAR 0x01e1, 1000BASE-T control 0x0300. Linux (`mii-tool
  -vv`, Fedora) has 0x1000, 0x05e1, 0x0300: the same, except that Linux
  advertises symmetric pause (0x0400) and FreeBSD's bge does only for the
  media option "flowcontrol". Linux' own self test (`ethtool -t end0
  offline`) passes its loopback tests on the same chip.
- **Jumbo frames** run at a steady 8,474 frames/s whatever the checksum
  mode, about 62 % of the line. Not the copies from non-cacheable memory:
  with `cached_packet_buffers true` in the driver's settings it was 600
  Mbit/s too. Whether a cable link does the same is open.
- **Found and fixed on the way** (both in the compat layer, so for every
  FreeBSD driver, x86 too):
  1. **The generic PHY driver won.** Since upstream's 368d09fdac (2025-09)
     `__haiku_probe_drivers()` took the highest probe result, but our
     results are FreeBSD's reversed (`BUS_PROBE_SPECIFIC` 0 is best,
     `BUS_PROBE_GENERIC` 100 worst): `ukphy` was chosen over `brgphy` for
     this PHY (BCM57765, OUI 0x001be9 model 0x24), and over any specific
     PHY driver listed with it elsewhere. The lowest wins again.
  2. **Bad TCP and UDP checksums were reported good.** The compat layer
     flagged every frame with `CSUM_DATA_VALID` as checked
     (`NET_BUFFER_L4_CHECKSUM_VALID`), but bge (and msk, fxp, ...) put the
     sum the chip computed into `csum_data` and leave the comparison to
     the stack: only `CSUM_PSEUDO_HDR` with 0xffff is a good checksum. The
     loopback's "wrong checksum" runs show the chip's flag on every such
     frame, with a sum that is not 0xffff.
- One round with `cached_packet_buffers true` lost nothing either; one of
  its frames (checksum by the chip) came back with 0xff.. where the TCP
  checksum was to be 0x00.. (only that byte was logged): the "negative
  zero" now counted as equal, presumably. The mode stays off by default.

Not tried, and how: a link partner (a cable to a switch: `ifconfig`
shows the link and its speed, DHCP gets a lease, `ping` and a 1 GB copy
both ways), autonegotiation's result at 10, 100 and 1000 Mbit/s, the link
lost and back (cable out, in), flow control against a partner, and the
power saved with the jack unused (Sleep "Not seen" 6).

## USB Type-C port controllers, USB hot plug

Two pieces, **neither has ever run**:

- `src/add-ons/kernel/drivers/power/apple_cd321x` listens to the port
  controllers ("apple,cd321x", at 0x38 and 0x3f of I2C bus 0; after
  OpenBSD's `tipd.c` and m1n1's `tps6598x.c`): it reads each port's status,
  takes their shared interrupt (pin 106 of `pinctrl@23c100000`, low while a
  controller has an unmasked event; the pin controller's group 0 is AIC
  input 190, vector 222), and reports a port's role when it changes: host
  (a device was plugged in), nothing (the plug was pulled), device (anything
  else is plugged in). Off unless
  `/boot/home/config/settings/kernel/drivers/apple_cd321x` says
  `enable true`; `interrupt false` there makes it read only (no write to the
  controllers, no interrupt, a look every `poll_interval` ms).
  `APPLE_LAB_TYPEC = 1 ;` gives a lab image the file, with
  `interrupt false` and `trace true` for the first try.
- The USB controllers (`xhci_fdt.cpp`, `XHCI::PlatformConnected()`) act on
  the reports only if the `xhci` driver settings say `apple_hotplug true`
  (`APPLE_LAB_USB_HOTPLUG = 1 ;`): for "host" the controller starts over
  (devices detached, halted, the DWC3 core's soft reset and host mode as at
  boot, the xHCI's reset and set up, the hub looks again), for "nothing"
  whatever was attached is detached, for "device" nothing is touched.
  `apple_hotplug_reset xhci` leaves the DWC3 core's reset out (what OpenBSD
  does: the xHCI's reset alone).

What could be tried without the Mac was: the role rule and the way through
the device tree, on the build host (below); and the USB controller's part
that is not Apple's, in QEMU, with a test hook that is not in the tree
calling `XHCI::PlatformDisconnected()` and `PlatformConnected()` on the
emulated xHCI of the "virt" machine while a keyboard, a tablet and a stick
were attached (the system on NVMe): the devices are let go, the controller
is halted, reset and set up again, and all three are found again and work
(the stick's first 16 MiB read back the same), twice in a row. The first
version hung there: it explored the bus from the caller's thread, which
deadlocks with the stack's explore thread over the device manager's lock;
the explore thread does it now.

Which is which on the lab Mac (the driver's host test resolves the real
device tree: `src/add-ons/kernel/drivers/power/apple_cd321x/test/run.sh
state/ref/fedora-7.2.12.dtb`):

| Port controller | Connector | USB controller | In the lab |
| --- | --- | --- | --- |
| `usb-pd@38` | "USB-C Back-right" | `usb@382280000` | the tether to the Pi: a host on the other end, and m1n1's own port under the hypervisor |
| `usb-pd@3f` | "USB-C Back-left" | `usb@502280000` | the USB stick |

**The tether.** The Pi is a host, so the Mac's end of that cable is a
device's (upstream facing): its controller's Status register says so, and
`cd321x_port_role()` gives "host" only if a plug is in, the connection
state is "connected", the Status register says "downstream facing" **and**
the Data Status register was read and does not say "upstream facing".
Everything else that is plugged in is "device", for which the USB
controller is never reset or set up. Two limits to know: at boot the DWC3
cores are still both set up as hosts as before, whatever is on the other
end (the port controller's driver comes later and changes nothing at its
start); and under the hypervisor `usb@382280000` is m1n1's, so the reports
for it find no controller ("B_ENTRY_NOT_FOUND", logged with `trace true`).

### Test steps

Each stage in a new boot, as a hypervisor guest first (a serial console,
and the tether port not ours). The settings files can be written on the
running system instead of building an image (`lab.sh sh 'echo "enable
true" > /boot/home/config/settings/kernel/drivers/apple_cd321x'`, then
`shutdown -r`).

**1. Read only** (needs the I2C stage to pass):

	# UserBuildConfig: APPLE_LAB_I2C = 1 ; APPLE_LAB_TYPEC = 1 ;
	jam -q @minimum-apple build
	tools/lab.sh stick && tools/lab.sh ssd && tools/lab.sh run
	tools/lab.sh log 'apple_cd321x|apple pinctrl'

Pass: for each controller a line `usb-pd@3f (USB-C Back-left): mode "APP
", power state 0, power status 0x..., interrupt mask 0x..., events 0x...,
USB controller usb@502280000` and a line `... at the start: status 0x...
(plug, connection state 6, not flipped, power source, data downstream
facing), data status 0x...: host` for the port with the stick, and for the
tether port `(plug, ..., power sink, data upstream facing) ...: device`.
Compare with Linux: `lab.sh fed 'grep . /sys/class/typec/port*/{data_role,
power_role,orientation}'` (the role in brackets). A mode other than "APP "
or a power state other than 0 is a finding (the controller is not in its
running state: m1n1's `tps6598x_powerup()` shows what to send). Nothing is
written to the controllers in this stage.

**2. The interrupt**: comment `interrupt false` out, restart.

	tools/lab.sh log 'apple_cd321x|apple pinctrl|unhandled io interrupt'

Pass: `apple pinctrl: usb-pd@..: interrupt of pin 106 (trigger 8) in group
0, vector 222; pin register 0x... -> 0x...`, no `Disabling unhandled io
interrupt 222` (that would mean the pin's status bit is not what the
handler asks for: the kernel then switches the vector off and the driver
goes on by the clock), no `interrupts in a row without an event`, and no
`a plug event was found by looking, not by its interrupt` when something
is plugged in. Events without anyone at the Mac, in a native run
(`lab.sh airos`; not under the hypervisor, whose link this is): cut the
Pi's VBUS and bring it back, `lab.sh pi 'sudo uhubctl -l 1-1 -a off; sleep
5; sudo uhubctl -l 1-1 -a on'` (untried; any way to make the Pi's port drop
VBUS will do). Expected in `lab.sh alog apple_cd321x`: `usb-pd@38 ...
changed: ... (no plug ...): nothing plugged in`, then `changed: ... (plug,
... upstream facing) ...: device`, and with `apple_hotplug` on, `xhci:
usb@382280000: the port is a device's now (a host is connected): left
alone`. That is the tether rule seen working.

**3. Hot plug** (someone at the Mac): `APPLE_LAB_USB_HOTPLUG = 1 ;` (or the
`xhci` settings file with `apple_hotplug true`), started from the SSD so
that the stick's port is free. (In a start from memory xhci reads only the
boot archive's settings: `APPLE_LAB_XHCI_SETTINGS`, "USB 3" below.)

	tools/lab.sh alog 'xhci|apple_cd321x|usb hub|usb_disk'
	tools/lab.sh ash 'listusb'

Pull the stick: `apple_cd321x: usb-pd@3f ... nothing plugged in`, `xhci:
usb@502280000: unplugged`, and `listusb` loses it. Plug it in: `... host`,
`xhci: usb@502280000: new connection as host`, `Apple DWC3 core ... up`,
`started over: No error; usbcmd ..., usbsts ..., port 0 0x...` (bit 0 of
the port status is "connected"), and the stick is in `listusb` and mounts.
Then: again, flipped; a hub with a keyboard; a second pull and plug; the
other port (the tether's cable out, a device in). If nothing enumerates
after "started over", try `apple_hotplug_reset xhci`, and after that the
USB 2 PHY's reset, which nothing does yet: Linux' `dwc3-apple.c` notes say
the port controller resets a repeater on the USB 2 lines at every plug and
the PHY has to be reset to match (m1n1's `usb_phy_bringup()` has the
registers; check that its `atc-phy` base is the device tree's "usb2phy"
region before writing there).

**4. The tether stays what it is**: with `apple_hotplug true`, natively,
the Pi still catches m1n1 at the next restart (`lab.sh fresh`), and the
log has no `new connection as host` for `usb@382280000`.

### Assumed, not verified

The port controllers:

1. **Registers** as OpenBSD and m1n1 have them: a read sends the register
   number and gets a count byte and the bytes. The interrupt registers
   (event 0x14, mask 0x16, clear 0x18) are read and written with 8 bytes, as
   OpenBSD and Linux do on these Macs; m1n1 saves 9 (it also serves other
   models). A ninth mask byte would stay as Apple's boot loader left it.
2. **Status (0x1a) and Data Status (0x5f) fields** are those of TI's
   TPS6598x (plug bit 0, connection state bits 1 to 3, orientation bit 4,
   power role bit 5, data role bit 6; Data Status bit 7 "upstream facing"),
   which Linux' tipd driver uses for these controllers too.
3. **The plug event** is bit 1 of the event register on Apple's variant
   (OpenBSD) and comes for a plug and for a pull. The mask is set to that
   bit alone; the mask found is written back when the driver goes.
4. **The pin**: `GPIO_PIN(pin) = 4 * pin` with the mode in bits 1 to 3
   (3: interrupt while low, 7: off), input enable bit 9, group bits 16 to
   18; a group's status bits at `0x800 + 64 * group + 4 * (pin / 32)`,
   cleared by writing them (OpenBSD's `aplpinctrl.c`). The handler switches
   the pin's interrupt off until the thread has cleared the controllers'
   events over I2C. The pin becomes a plain input of function 0 in group 0;
   its register before and after is in the log.
5. **No command is needed**: m1n1 put the controllers into power state 0
   before the kernel started.
6. **300 ms** (`debounce`) after a new plug are enough for the roles to be
   settled; a role that changes later is reported then.
7. **Under the hypervisor** m1n1 does not talk to `usb-pd@38` while the
   guest runs, and does not mind its interrupt mask being set (it left it
   at 0; nothing but this driver takes the pin's interrupt).
8. Read only (`interrupt false`), a pull and a plug within one
   `poll_interval` are not seen.

Hot plug:

9. **What these cores need for a new connection.** OpenBSD resets the xHCI
   and sets it up again; this does that after the DWC3 core's own soft
   reset and host mode set up, the sequence that works at boot. Whether
   the USB 2 PHY needs its reset too is open (step 3 above).
10. **After the reset** the root port shows the device ("connected") and
    has power; the hub is told to look at every port again, and a port
    without power gets it.
11. **The DARTs stay in bypass** over the core's reset (they are devices of
    their own, and the power domain stays on).
12. **A pulled plug**: the stack's devices are detached by reporting every
    root port as disconnected until the explore thread has let them all go
    (10 s at most; a controller with a device left is not reset). Nothing
    of the controller is touched. If a root port went on reporting a device
    that is gone, the hub would try to set it up again and again.
13. **The role at boot** is reported once when the port controller's
    driver starts (`USB_PORT_ROLE_INITIAL`, since 2026-12-02; seen on the
    Mac for both ports): the USB controller only notes it (the role, the
    orientation) unless `apple_usb3_initial` asks it to start over for
    SuperSpeed.

## USB 3 (SuperSpeed)

SuperSpeed needs the port's Type-C PHY (`drivers/common/apple/
apple_atcphy.cpp`, compiled into xhci) set up for the plug's orientation,
the DWC3 core held in reset meanwhile, and the core's PIPE interface
switched from the "dummy PHY" to the USB 3 lane afterwards
(`apple_port_start()` in `xhci_fdt.cpp`). Only for the ports the `xhci`
settings name; every other port is set up as before (USB 2):

	apple_usb3 usb@502280000        # node names; never the tether's
	apple_usb3_orientation flipped  # auto (default) | normal | flipped
	apple_usb3_initial false        # auto: act on the port controller's
	                                # report at its start (not for the
	                                # controller of the boot volume)
	apple_usb3_trace false          # every PHY register written

The orientation: given, or (`auto`) from the port controller's driver
(`apple_cd321x`, needs `APPLE_LAB_I2C` and `APPLE_LAB_TYPEC`), which
reports it with every new plug and, since 2026-12-02, once at its start.
With `auto` and nothing reported yet the port stays a USB 2 port.

**Where the settings have to be.** In a start from memory (`lab.sh run`,
`lab.sh native`) xhci is a module of the boot archive, and the loader reads
driver settings from the archive, not from the system it mounts: a lab file
named by `APPLE_LAB_XHCI_SETTINGS` in the build directory's
`UserBuildConfig` goes into the archive and the image (the lab's is
`state/usb3/xhci.settings`). Rebuild the archive after changing it.

	# build-hw/UserBuildConfig: APPLE_LAB_XHCI_SETTINGS = .../state/usb3/xhci.settings ;
	jam -q -j20 haiku_loader.efi airos-apple-boot-archive
	LAB_BUILD=/mnt/HaikuWork/m1imac/build-hw tools/lab.sh run
	tools/lab.sh log 'xhci: usb@502|SuperSpeed|usb hub'
	tools/lab.sh sh 'listusb -v /dev/bus/usb/0/1 | head -12'
	tools/lab.sh sh 'dd if=/dev/disk/usb/0/0/raw of=/dev/null bs=1M count=500'

Pass: `Type-C PHY phy@503000000, calibration lists (...): 11 10 91 68 68 4 4`
(m1n1 copies them into the tree; without them: "USB 2 only"), `USB 3: power
0x1b/0x3, misc 0x5; pipe mux 0x8 ...`, `lane mode 0x252, crossbar 0x111`
(flipped; not flipped: 0x489, 0x110, misc 0x1), `SuperSpeed port 2: a device
connected after N ms (port status 0x21203)`, `usb hub 2: port 1: new device
connected`, the stick at "USB Version 3.0" with "Max Endpoint 0 Packet .. 9".
Under the hypervisor the stick is `/dev/bus/usb/0/1`; natively the tether's
controller is bus 0 and the stick `/dev/bus/usb/1/1` (its disk is still
`/dev/disk/usb/0/0`).

**What was seen (2026-12-02, back-left port, the lab's AV adapter, plug
flipped):**

| | air/OS, high speed | air/OS, SuperSpeed (guest) | air/OS, SuperSpeed (native) | Linux |
| --- | --- | --- | --- | --- |
| 500 MiB from block 0 | 30.1 MB/s | 69.7 MB/s | 70.4 MB/s | 138 MB/s (`iflag=direct`) |
| 500 MiB from 1000 MiB | 30.0 MB/s | 80.3 MB/s | 81.9 MB/s | 138 MB/s |

The SHA-256 of 300 MiB from 2000 MiB is the same at high speed, at
SuperSpeed, natively and as a guest. The 2.4 GHz receiver (25a7:fa61,
`usb_hid`) and the AV adapter's Billboard device stay behind the adapter's
USB 2 hub on the USB 2 root port. Forced to the wrong orientation the link
does not train ("Inactive"), the attach waits 1.5 s, and the stick comes up
at high speed behind the hub (the hub warm resets the dead SuperSpeed port
every 10 to 20 s afterwards). With `auto` the port stays at USB 2 and the
log has `port controller found "host" (plug flipped) at its start`.

**How the sequence was checked.** Linux was traced bringing up this port:
Fedora as a guest of m1n1's hypervisor, which is a bundle without the EFI
application (U-Boot then starts the GRUB of the EFI system partition m1n1
names, and GRUB its default, Fedora):

	tools/lab.sh bundle --var "chosen.asahi,efi-system-partition=cd3ca640-1ca5-4577-b9ac-4dbc4bab5bec"
	tools/lab.sh boot -m m1n1/proxyclient/hv/trace_atc.py   # traces atc-phy1, usb-drd1
	tools/lab.sh fed 'lsusb -t'                             # Fedora answers as usual
	tools/lab.sh hv break; tools/lab.sh hv cmd "__import__('builtins').exec(open('/home/airos/m1/tools/atc_snapshot.py').read(), globals())"; tools/lab.sh hv cmd cont

(`tools/pi/atc_snapshot.py` prints the registers that matter; `lab.sh sync`
copies it.) The trace and the snapshot are in `state/usb3/`
(`linux-atc-trace.log`, Linux' driver starts at its line 739;
`linux-snapshot.txt`). The host test replays air/OS' sequence with the
Mac's lists and compares it with the trace:

	src/add-ons/kernel/drivers/common/apple/test/run.sh \
		state/ref/fedora-7.2.12.dtb m1n1 state/usb3/linux-atc-trace.log 739

157 writes each, in the same order; what differs and why is in
`test/expected-diff.txt`. Fedora's `/dev/mem` is no way to read these
registers: `IO_STRICT_DEVMEM` keeps a driver's registers from it.

### Not yet run, and how

1. **SuperSpeed by hot plug** (someone at the Mac; `apple_usb3
   usb@502280000`, `apple_usb3_orientation auto`, `apple_hotplug true`,
   started so that the stick is not the boot volume: natively from the SSD
   with an image of this build). Pull the stick, plug it in the other way
   round, again the first way: each time `new connection as host (plug
   flipped)` or without, the PHY lines (`USB 3: ... lane mode 0x252` or
   `0x489`), `SuperSpeed lane set up`, and the stick at USB 3.0 in
   `listusb -v`. Then a USB 2 device alone, a USB 3 hub, the stick pulled
   during a `dd`.
2. **The start-up upgrade** (`apple_usb3_initial true`, `auto`, the stick
   not the boot volume): `port controller found "host" (plug flipped) at
   its start: the controller starts over for SuperSpeed`, then as above.
3. **Nothing plugged in after an unplug**: the PHY stays in USB 3 mode with
   nothing attached until the next plug (as the plan's first version has
   it); Linux powers it down. Watch `tools/lab.sh watts`.

## CPU frequency scaling

`src/add-ons/kernel/power/cpufreq/apple_cluster` is a cpufreq module for the
M1's two clusters (after OpenBSD's `aplcpu.c` and m1n1's `cpufreq.c`).
**It has never run.** Each cluster has one P-state for its four cores, set
through a register of its controller
(`performance-controller@210e20000` for the efficiency cores,
`@211e20000` for the performance cores); the device tree gives the
operating points: 600 to 2064 MHz in five steps (P-states 1 to 5) for the
efficiency cores, 600 to 3204 MHz in fifteen for the performance cores, of
which the last three (3096, 3144, 3204 MHz) are "turbo-mode" points. The
scheduler asks every CPU for more or less performance as its load changes;
a cluster runs at what its most demanding core asks for. A core that idles
asks for nothing, and a cluster whose cores all idle is brought down to
its slowest point by a kernel daemon within 200 ms (the scheduler asks only
when it switches threads).

It does not load unless the kernel settings
(`/boot/home/config/settings/kernel/drivers/kernel`) say so:

	apple_cpufreq true
	apple_cpufreq_trace true        # every 10 s in the syslog: what it did
	#apple_cpufreq_max_mhz 2988     # see below

`APPLE_LAB_CPUFREQ = 1 ;` gives a lab image that file. Without the first
line the syslog says "apple cpufreq: off" and "no valid cpufreq module
found", and everything is as before.

**What the cores run at today.** Nothing in air/OS sets or measures it: the
3204 MHz that About and `sysinfo` show for the performance cores is the
device tree's maximum. m1n1 leaves the clusters in the P-states of its own
table (`t8103_clusters` in `src/cpufreq.c`): 5 for the efficiency cores,
their fastest (2064 MHz), and 7 for the performance cores, which the device
tree makes 1956 MHz. If that is what the module finds (its first lines say),
the performance cores have run at 61 % of their top speed all along, and
scaling is not only a matter of power. The module is careful about it: a
cluster never runs faster than it was found, unless
`apple_cpufreq_max_mhz` names a limit; then up to the point at or below
it, and never a turbo-mode point (those are not for all four cores at
once, and nothing here watches temperatures).

### Test steps

As a hypervisor guest first.

	# UserBuildConfig: APPLE_LAB_CPUFREQ = 1 ;   (or the two lines by hand)
	jam -q @minimum-apple build
	tools/lab.sh stick && tools/lab.sh ssd && tools/lab.sh run
	tools/lab.sh log 'cpufreq|scheduler switches'

1. **It loads, and what it finds.** Expected: `found power/cpufreq module:
   power/cpufreq/apple_cluster/v1`, then `apple cpufreq: cluster 0 at
   0x210e20000: 4 CPUs, 5 points from 600 to 2064 MHz, found at 2064 MHz
   (P-state 5, command 0x..., status 0x...), used up to 2064 MHz` and
   `cluster 1 at 0x211e20000: 4 CPUs, 15 points from 600 to 3204 MHz, found
   at 1956 MHz (P-state 7, ...), used up to 1956 MHz`, and `scheduler
   switches: ..., cpu load tracking: true`. "found at" answers what the
   cores run at today. A line `apple cpufreq: not used: ...` says what was
   not as expected (then nothing was written, and nothing changed).
   Linux for comparison: `lab.sh fed 'grep . /sys/devices/system/cpu/
   cpufreq/policy*/{scaling_cur_freq,scaling_available_frequencies}'`.
2. **Idle.** After a minute at the desktop, `lab.sh log 'apple cpufreq'`
   (the trace, every 10 s): both clusters mostly at 600 MHz, "the
   hardware: N" the same P-state as the one before it, "times busy" small
   against "changes". Any time: `lab.sh sh 'kernel_debugger "x@!apple_cpufreq;
   continue"'` (as a guest; the output is on the serial log).
3. **Load.** `lab.sh sh 'for i in 1 2 3 4 5 6 7 8; do (while :; do :; done)
   & done; sleep 30; kill $(jobs -p)'`: during it both clusters at their
   limit, afterwards back down within a second or two.
4. **Nothing got slower.** The same single thread job with the module off
   and on, a few runs each: `lab.sh sh 'time sh -c "i=0; while [ \$i -lt
   500000 ]; do i=\$((i+1)); done"'`. With the default limit the times
   should be within a few percent (the job starts on a cluster that is
   slow and has to ask its way up: 22 requests from the slowest point to
   the fastest of fifteen at the scheduler's largest step).
5. **Power.** `tools/lab.sh watts` idle at the desktop, module off and on
   (the plug showed 17 to 25 W so far).
6. **The limit lifted**: `apple_cpufreq_max_mhz 2988`, restart. The first
   lines say "used up to 2988 MHz" for cluster 1; the job of step 4 should
   take about two thirds of the time. Watch the plug's power under the
   load of step 3, and the machine: nothing here reads temperatures (the
   system management controller runs the fan by itself).

### Assumed, not verified

1. **The registers** (OpenBSD, m1n1): the command register at 0x20, 64
   bits: the wanted P-state in bits 0 to 4 (and again in 12 to 15), "set"
   bit 25, "busy" bit 31; the status register at 0x50 with the P-state the
   cluster is in in bits 4 to 7 (the M1's layout: only controllers
   compatible with "apple,t8103-cluster-cpufreq" are taken).
2. **A switch is one write** of the P-state with the "set" bit while the
   busy bit is clear; voltage and clock follow by themselves. The module
   never waits for a switch to end: a request that finds the cluster busy
   is dropped, the next one tries again ("times busy").
3. **The second P-state field** (bits 12 to 15) is written with the first
   if the boot loader left the two equal (m1n1 writes both on the M1),
   else left alone (OpenBSD writes the first only). The first lines say
   which.
4. **"opp-level" is the P-state number**, and the cluster is in one of the
   table's when the module loads; else it does not load.
5. **The controllers need no power domain or clock** switched on: m1n1
   reads and writes them, and the device tree names none.
6. **From any core**: a cluster's register is written by whichever of its
   cores the scheduler runs the request on.
7. **The scheduler** starts tracking the CPUs' load once a cpufreq module
   is there (as on every x86 machine): its decisions change with that, not
   only the clocks.
8. **Rates**: a cluster's P-state rises at most every millisecond and
   falls at most every 20 ms; the hardware takes up to 56 us for a switch
   ("clock-latency-ns").
9. **As a guest** of m1n1's hypervisor the registers are the hardware's
   (nothing traps them).
10. **Which cores idle** is told by the ID of the thread a CPU runs: CPU
    n's idle thread is thread n + 1 (checked by name when the module loads;
    a CPU for which it does not hold always counts as busy). A cluster
    stays fast for up to 200 ms after its last core went idle.

## CPU idle: deep WFI

Idle cores power down in Apple's "deep WFI" (`arch_cpu_idle.cpp`,
`arm64_apple_deep_wfi()` in `arch_cpu_suspend.S`; BOOT.md "Idle cores").
On by default on the M1 and the SoCs Linux' `cpuidle-apple` lists, natively
and as a guest of the hypervisor. The kernel settings
(`/boot/home/config/settings/kernel/drivers/kernel`):

	cpu_power_down false            # plain WFI only
	cpu_power_down_min_idle 1000    # us: recent idle periods and the time
	                                # until the core's timer must be this long

The syslog's first lines say what it does: `arm64 idle: idle cores power
down (Apple deep WFI) after idle periods of 1000 us, EL2` (or `EL1, a
guest`), then for each core at its first deep WFI `general purpose
registers lost, FP/SIMD registers lost; HID5 0x... kept, CYC_OVRD 0x2000000
kept` ("lost" is what shows the core really was powered down; HID5 holds
chicken bits m1n1 set; at EL1 only the first part).

`schedperf` (`docs/airos/scheduler`, `build.sh`; copy it over with
`mcp file_put`) reads and changes it at run time, which is how on and off
are compared within one boot:

	tools/lab.sh ash '/boot/home/schedperf idledetail'   # per core: entries/ms down/
	                                                     # wake-ups without an interrupt/
	                                                     # GPRs lost/FP lost
	tools/lab.sh ash '/boot/home/schedperf powerdown off' # WFI only (on: back)
	tools/lab.sh ash '/boot/home/schedperf minidle 100'   # the threshold, us

The measurement scripts of 2026-12-02 (they run on the Mac and read the
SMC's `PSTR` once a second, so the network is quiet meanwhile; the plug's
1 W steps are too coarse for idle differences) are in
`state/cpu-idle/`: `idle-ab.sh <settle> <samples> on off ...`,
`load-ab.sh <interval us> <seconds> off 1000 100 0 ...` (a `wakelat
timer` thread meanwhile), `busy-ab.sh`, `soak.sh <minutes>`, and
`summarize.py` for their output. Linux: `linux-ab.sh <seconds>` in Fedora
switches its "CPU PD" state off and on through
`/sys/devices/system/cpu/cpu*/cpuidle/state1/disable`.

**What was seen (2026-12-02, M1 iMac, 140 nits, minimum lab image from the
stick, kernel and archive started from memory with `lab.sh native`: EL2):**

| | WFI only | deep WFI | Linux, CPU PD off | Linux, CPU PD on |
| --- | --- | --- | --- | --- |
| idle desktop, system power (PSTR, 3 x 30 s each) | 19.71 W | 19.18 W | 20.25 W | 19.62 W |
| plug | 23.0 W | 23.0 W | 23 W | 23 W |
| the full image's desktop, from the SSD, PSTR | 20.10 W | 19.66 W | | |
| plug | 24 W (twice), 19.8 W (once) | 23.0 W | | |
| a thread waking every 2 ms | 19.70 W | 19.17 to 19.21 W | | |
| one thread busy | 26.0 W | 23.1 W | | |
| its timer wake-ups late by (mean, p99) | 6.6, 8 us | 14 to 18, 21 us | | |
| semaphore ping-pong between two threads (round trip) | 3.3 us | 3.4 us | | |
| eight busy threads, work done in 10 s | 171.5 / 201.7 M | 171.7 / 201.7 M | | |

- The threshold (0, 100 or 1000 us) made no difference to the power of
  the 2 ms load; it decides how many wake-ups pay the 10 us exit.
- The busy thread's case is where most is saved: its cluster runs at a
  high P-state, and the cluster's idle cores sat in WFI at that voltage.
- Natively no core was ever woken without an interrupt; as a guest each
  core is woken about a thousand times a second by the hypervisor's own
  tick (all counted as "without an interrupt") and goes back down.
- Soak, 10 minutes (`soak.sh 10`: idle, eight busy threads for 5 s every
  minute, a 1 s and a 10 ms timer thread all along, a ping a second from
  the build server): 610 of 610 pings (2.9 to 10 ms, Wi-Fi), the 1 s timer
  at most 31 us late, the 10 ms timer 27 us at p99.9 and once 1.7 ms;
  the same for 5 minutes with deep WFI off: 1 s timer 7 us late at most,
  10 ms timer 11 us at p99.9 and once 2.3 ms, so that one late wake-up is
  not deep WFI's. Pings 3.25 ms on average with it, 3.17 ms without.
- **Eight busy threads** (`wakelat fair 8 5`, which now prints each thread's
  work): usually three threads on performance cores at full speed, three
  at 5.16 M, two sharing (6.9 and 2.4 M), 69.5 M in all; for a while in
  the first boot 85.8 M. Now and then a run does less (47 to 58 M, one core
  left out for the whole 5 s): 3 of 20 runs with deep WFI and 2 of 20 in a
  boot with `cpu_power_down false` from the start. That is the scheduler's
  placement on these cores, not deep WFI's, and is left open.

The full image with this kernel is built from the `apple-hwtest` tree in a
build directory of its own, `/mnt/HaikuWork/m1imac/build-airos-hw`
(configured fresh, never copied: a copied build directory loses the
files' attributes, which the host build keeps by inode), with `build-airos`' `UserBuildConfig`.
  CPUs 1 to 3 (efficiency cores that hardly get work) powered down 77, 58
  and 50 times in 23 minutes, CPUs 4 to 6 (performance cores) about 390000
  times each; 86 % of all CPU time was spent powered down.

## SSD TRIM

`apple_nvme` takes `B_TRIM_DEVICE` (what `fstrim` sends; nothing in air/OS
trims by itself) as `nvme_disk` does: the byte ranges become blocks (partial
blocks at the ends stay), and up to 256 of them go in one NVMe Dataset
Management command with the "deallocate" attribute, its range list in a
page of DMA memory the NVMMU's TCB names (as for a write: data to the
device, the TCB's length the command's, here 0, as Linux has it). **It
has never run.** It is there only if

- the controller says it has the command (Identify Controller, ONCS bit
  2; the start's log line now says `optional commands 0x..., TRIM` or `no
  TRIM`: Linux turns discard on for this disk, so "TRIM" is expected);
- writing is on (`writable true`), else `Read-only device`;
- every range lies inside `write_first_block` to `write_last_block`: all
  are checked before anything is sent, and one outside refuses the
  request (`apple_nvme: trim of blocks A to B refused: outside the
  writable range`), as a write is refused.

The checks pass a host test with the lab Mac's disk and partition
(`src/add-ons/kernel/drivers/disk/apple_nvme/test/run.sh`: the edges of
the range, ranges across them, partial blocks, 256 and 257 ranges, a
range longer than one DSM range can be).

### Test steps

Natively or as a guest, started from the SSD's air/OS partition with the
lab's `apple_nvme` settings (writable, the partition's range). Only the
air/OS partition is ever trimmed in these steps; even a wrong check could
reach nothing else.

1. **It is offered.** `tools/lab.sh log apple_nvme`: `optional commands
   0x..` with `TRIM`. Without it, nothing else to try.
2. **Refusal** first, where a mistake costs nothing: write a settings file
   whose range is the partition's first half (`write_last_block` =
   89056006 + 4800000), restart, and trim a piece of the second half
   through the raw device:

	tools/lab.sh sh 'fstrim --discard-device -f -o $((95000000 * 4096)) -l 1048576 /dev/disk/nvme/0/raw'

   Expected: `Trimming failed: Read-only device`, and `trim of blocks
   95000000 to 95000255 refused` in the log. Then the real settings back.
3. **A volume** (the air/OS partition mounted at `/boot`): first a test
   file with a known checksum (the 512 MiB of the write test), then

	tools/lab.sh sh 'fstrim -f -v /boot'

   Expected: `Trimmed N bytes`, `apple_nvme: first trim: K ranges, M
   blocks from block B` with B inside the partition, no `failed` and no
   timeout. The test file's checksum is the same afterwards and after a
   restart; `checkfs /boot` is clean.
4. **Nothing else changed**: `run/nvme/fedref.sh` in Fedora, the 14
   reference ranges outside the partition hash as before.

### Assumed, not verified

1. **ONCS bit 2** is what the controller says if it takes the command, and
   it does (Linux has discard on for this disk; that alone says Linux saw
   the bit).
2. **The NVMMU's TCB** for the command: opcode 0x09, "to the device", the
   range list's page as PRP1, length 0 (Linux fills it from the same field
   of every command). If the controller wanted the range list's size
   there, the command would fail, not trim elsewhere.
3. **No limits** beyond the command's own: at most 256 ranges, each at most
   2^32 - 1 blocks (the controller gives no Dataset Management limits in
   Identify that this driver reads).
4. **A deallocated block** reads back as zeros or its old data; nothing
   here depends on which.

## Sensors

`src/add-ons/kernel/drivers/power/apple_smc_sensors` publishes the
controller's sensors. **It has never run.** Which: the subnodes of the
controller's "hwmon" node (on the lab Mac `PSTR` total system power,
`PDTR` AC input power, `PMVR` a 3.8 V rail the Mac lacks, `TH0x` the NAND
flash's temperature, `VD0R` and `ID0R` AC input voltage and current), and,
if the controller has them, `F0Ac` (the fan, rpm), `TW0P`, `Ts0P`,
`Ts1P`, `TB0T` and `TCHP` (OpenBSD's `aplsmc.c` reads those). A key is used
only if the controller's key information says "flt " and 4 bytes (the new
`get_key_info()` of the `apple_smc` module, command 0x13); the others are
named once in the log as "not used". Nothing is written to the controller.

- `/dev/power/apple_smc_thermal/<n>`, one for each temperature, read as
  `  Current Temperature: 38.6 C` (the text of the other thermal drivers:
  AirTop scans `/dev/power` for "thermal" and shows the hottest;
  `B_GET_DEVICE_NAME` gives the label);
- `/dev/power/apple_smc/sensors`, all of them, a line each:
  `PSTR Total System Power: 17.600 W`, `F0Ac Fan Speed: 1200 rpm`.

It loads when something opens `/dev/power` (power_daemon does at boot), is
on in every arm64 image, and `enable false` in
`/boot/home/config/settings/kernel/drivers/apple_smc_sensors` switches it
off.

### Test steps

Any image (the boot archive from the same tree: the `apple_smc` module has
the new key information command), as a guest or natively:

	tools/lab.sh log 'apple_smc'
	tools/lab.sh sh 'ls /dev/power/apple_smc /dev/power/apple_smc_thermal'
	tools/lab.sh sh 'cat /dev/power/apple_smc/sensors'
	tools/lab.sh sh 'cat /dev/power/apple_smc_thermal/0'

Expected: `apple_smc_sensors: PMVR (3.8 V Rail Power): not used: Name not
found` (the key this Mac lacks), the same for keys of the laptops, and
`N sensors, M of them temperatures`. The values close to the module's own
log line at boot (`apple_smc: sensor PSTR (Total System Power): 17.6...
W`) and to Linux': `lab.sh fed 'sensors'` (macsmc-hwmon). The fan: if
`F0Ac` is there, its rpm should rise under load (the CPU frequency test's
load loop) and fall again; if it is "not used", note what the log says.
AirTop (full image) shows the flash's temperature as the machine's.

### Assumed, not verified

1. **Key information** (command 0x13) puts the key's size, its type (four
   characters) and flags into the shared memory, as OpenBSD and Linux
   read it.
2. **"flt " values** are 32 bit IEEE floats, low byte first (what the
   module's log at boot already decodes sensibly).
3. **`F0Ac`** is the fan's actual speed in rpm on this iMac, and the iMac
   has one fan (OpenBSD reads it as a fan; Linux on this Mac lists no fan).
4. **Reading a key now and then** (whenever a program reads a device; AirTop
   does every second) costs the controller nothing that matters.

## Restart safety net (the SoC watchdog)

U-Boot leaves the SoC watchdog (`apple,wdt`, 24 MHz, at most 178 s) armed;
the kernel stops it early in the boot, restarts with it when the SMC is
not there (the kernel debugger's `reboot`), and since 2026-12-03 also
registers it as the kernel's hardware watchdog
(`headers/private/kernel/hardware_watchdog.h`,
`src/system/kernel/hardware_watchdog.cpp`): arm, pet, disarm, and a
**restart safety net**. Once a restart can no longer be cancelled (the
registrar's second phase, then again in `system_shutdown()` and at each of
its steps, with the step's limit and 15 s more) the watchdog is armed with
60 s: a restart that hangs anywhere after that ends in a reset. A power off
never arms it and disarms it on the way in (the SMC's "offw" stays off).
The registrar pauses it while the restart waits for a person (a crash
alert in the first three phases, a modal panel) and disarms it when the
shutdown is cancelled. There is no watchdog for the running system.

Kernel settings (`~/config/settings/kernel/drivers/kernel`):

	restart_watchdog false          # the safety net off
	restart_watchdog_timeout 90     # seconds, 10 to 178 (default 60)

15 s before the reset a kernel thread writes
`/var/log/restart_watchdog_report`, if the disk still takes it: the end of
the kernel's syslog buffer (the registrar's phases and the shutdown's
steps with their times in ms, which the syslog file does not get: the
syslog daemon ends in the fourth phase, and nothing after the third
phase's sync reaches the disk), the teams left, and every thread with its
state, what it waits for (semaphore, condition variable, mutex by name)
and its kernel stack, symbolized. The kernel debugger's `watchdog` shows
the state; `watchdog off` disarms it (a debugger session under the
hypervisor during a restart). User land: the generic syscall
`hardware_watchdog` (`headers/private/system/hardware_watchdog_defs.h`).

### Test steps

`run/i270/wdtest/wdtest` (`wdtest.c`, cross-built against the build
directory's libroot; not in the image) calls the syscall: `info`,
`arm <s>`, `pet`, `off`, and `hang`, which makes the next restart hang in
the kernel on purpose, after the teams have ended (the state of
airos-works/haiku#270: pings answered, sshd gone).

	cat run/i270/wdtest/wdtest | ssh ... m1air 'cat > /boot/home/wdtest; chmod +x /boot/home/wdtest'
	ssh ... m1air '/boot/home/wdtest info; /boot/home/wdtest hang; shutdown -r'
	# pings stop about 63 s later, Fedora answers about 50 s after that
	tools/lab.sh airos; ssh ... m1air cat /var/log/restart_watchdog_report

`run/i270/loop2.sh N` restarts the native install N times after a
workload (GPU processes killed with -9, the camera, the microphones, a
Bluetooth scan, 150 MB over Wi-Fi, every other time 400 MB still being
written when `shutdown -r` comes), copies any report to the build server
and calls a restart that takes more than 85 s SLOW, one that never reaches
Fedora a HANG (then the plug).

**What was seen (2026-12-03, M1 iMac, natively from the SSD):**

- `wdtest arm 30`: `info` 29998 ms left, 2 s later 27993, `pet` 29998
  again, `off` not armed. The counter runs at the device tree's 24 MHz.
- **A restart made to hang** (`wdtest hang`, after the teams ended): the
  network answered until 63 s after `shutdown -r`, Fedora answered at
  112 s (a normal restart: 52 s). The report (47 KB, 56 threads) had the
  registrar's phases and the shutdown's steps with their times, and the
  shutdown worker's kernel stack in `system_shutdown()`'s snooze. Once,
  at an image's first boot, the first phase waited 60 s for SystemUpdater
  (a user application, before the net is armed); the reset then came
  132 s after the command.
- `restart_watchdog false`: "restart safety net off (kernel settings)"
  at boot, `wdtest info` 0 s, the next restart without an "armed" line.
- **43 restarts after workloads** (5 with the image before, 32 with the
  net, 6 with the fix below; half of them with 400 MB still being
  written): 51 to 54 s each, no hang, no report, no SLOW one.
- **airos-works/haiku#270 reproduced**: a process that writes through
  NULL on SIGTERM (`run/i270/wdtest/crashterm.c`), left running, made
  `shutdown -r` hang for good with the image before the fix: 251 s later
  pings answered, ssh refused, mcp_server gone, 22 W; the plug ended it,
  the SSD's 14 reference ranges were unchanged. The registrar's fourth
  phase sends SIGTERM to every team that is left and kills it; the crash
  opened the debug_server's alert, the kill does not close it, and the
  registrar waited for it for ever (nothing after the third phase's sync
  reaches the syslog file, hence the last line "bcm4377: function level
  reset"). Fixed in the registrar: the same restart came back in 54 s;
  with a test hang added, the report shows the crash, "waiting for 1
  team(s) with a debugger's alert open", "team 338 ... is gone: not
  waiting for it", the fourth phase done in 0.6 s. What crashed in the
  two sightings is not known.
- Power off was not tried with the net (a switched-off Mac needs its
  button): the kernel disarms the watchdog on entering a power off, the
  registrar never arms it for one.

## Power button

The system management controller reports the power button (and, on the
laptops, the lid) as notifications on its RTKit endpoint once the key
`NTAP` is 1. **This has never run.** `src/add-ons/kernel/drivers/power/apple_smc_button`
asks for them through the `apple_smc` module (`set_notification_hook()`),
whose thread then looks at the controller's mailbox every 100 ms (nothing
of RTKit here takes an interrupt) and hands each notification over
without holding the module's lock. The driver publishes
`/dev/power/button/power` in acpi_button's form, which `power_daemon`
already watches on every machine:

- a short press (type 0x7201, button 1, state 1) reads as **2**, "ask
  first": `power_daemon` has the registrar shut down with its "Shut down?"
  dialog (Cancel, Restart, Shut down), where the other machines' buttons
  (1) shut down without asking. Without a desktop (no app_server) it
  does nothing and says so in the syslog. Reason: a Mac that switched
  itself off stays off until someone presses its button.
- "held a moment" (0xfe) is logged; "held long" (0x00, sent just before
  the controller cuts the power, about four seconds later) syncs the file
  systems; the power off itself is the hardware's.
- anything else: `apple_smc: notification 0x........ (type ..., ..., state
  ...) not handled` once for each kind.

It is on in every arm64 image (`enable false` in
`/boot/home/config/settings/kernel/drivers/apple_smc_button` switches it
off, and the notifications stay off then); it loads when `power_daemon`
opens `/dev/power/button` at boot. At restart and power off the module
switches the notifications off again, as Linux does.

References: Linux' `macsmc.c` and `macsmc-input.c` (GPL-2.0-only OR MIT,
used under MIT) and OpenBSD's `aplsmc.c` (ISC); m1n1's
`proxyclient/experiments/smc_watcher.py` watches them from the host.

### Test steps

As a hypervisor guest first, someone at the Mac for steps 2 and 3. **Never
choose "Shut down" in the dialog** (the lab Mac would stay off): Cancel or
Restart.

	# the boot archive too: its apple_smc module has to be the one the
	# button's driver was built against
	jam -q haiku_loader.efi airos-apple-boot-archive
	jam -q @minimum-apple build    # or the full image; nothing to switch on
	tools/lab.sh stick && tools/lab.sh ssd && tools/lab.sh run
	tools/lab.sh log 'apple_smc|power_daemon|registrar'
	tools/lab.sh sh 'ls -l /dev/power/button'

1. **On.** `apple_smc: notifications on: No error`, and `power` in
   `/dev/power/button`. Unasked notifications (power source, temperature)
   would show as `... not handled` lines now, one for each kind: note them
   (step 4).
2. **A short press** (a person): `apple_smc_button: the power button was
   pressed (1)`, and the registrar's "Shut down?" dialog on the screen
   (`tools/lab.sh shot`). Cancel. A second press: the dialog again.
3. **Held** (a person, a second or two, then let go before ten): `the power
   button is held down`; whatever comes after it. Holding it until the
   controller switches off is the hardware's own and leaves the lab Mac
   off: not in the lab.
4. **Linux for comparison**, for the codes: `lab.sh fed 'sudo evtest'`
   on "Apple SMC power/lid events" while someone presses the button.
5. **Restart still works** with the notifications on: `lab.sh sh 'shutdown
   -r'`; the log ends with `notifications off` and `restart`.

### Assumed, not verified

1. **The key `NTAP`** takes one byte, 1 to switch the notifications on and
   0 off (Linux and OpenBSD write it that way); without it the controller
   sends none.
2. **A notification** is a message on the SMC endpoint whose low byte is
   0x18 and whose upper 32 bits are the event: type in bits 16 to 31,
   button in 8 to 15, state in 0 to 7. The iMac's button is "1" (the
   laptops' Touch ID button "6").
3. **Polling the mailbox** every 100 ms keeps up: a press and its release
   are two messages; the queue holds 16 between two looks, and losing any
   is logged.
4. **The registrar's dialog** comes up for a press from `power_daemon`
   (`BRoster::Private::ShutDown(false, true, false)`, what the Deskbar's
   "Shut down" asks for); a press during the shutdown of another changes
   nothing.
5. **"Held long" leaves time to sync**: Linux says about four seconds.

## Headphone jack

`src/add-ons/kernel/drivers/audio/apple` is the driver of the jack (the
only sound output of this Mac that needs nothing but the SoC and one
codec). **It has never run.** Four pieces, each after its references:

- the I2S controller (`mca.cpp`, "apple,mca": cluster 2 of 6, the jack's
  port) and its clock (a channel of the NCO, from the 900 MHz reference):
  OpenBSD's `aplmca.c`/`aplnco.c`, m1n1's `hw/mca.py`/`hw/nco.py`; the frame
  is Linux' for this link (I2S, the codec a clock follower, 64 bit clocks a
  frame, slots of 32 bits);
- the audio DMA controller (`admac.cpp`, "apple,admac": channel 8 out,
  channel 9 in), behind stream 2 of the SIO DART, which it translates
  (or bypasses, if that DART is busy): OpenBSD's `apldma.c`, m1n1's
  `hw/admac.py`;
- the codec (`cs42l83.cpp`, a CS42L83 on I2C bus 1 at 0x48, the CS42L42's
  register map): the CS42L42 data sheet's registers and PLL table, m1n1's
  `experiments/audio_capture.py` for this codec on M1 machines (its reset
  line, the microphone's settings);
- the way through the device tree (`audio_tree.cpp`), which a host test
  checks, also on the lab Mac's real tree:

	src/add-ons/kernel/drivers/audio/apple/test/run.sh state/ref/fedora-7.2.12.dtb

  `codec@48: "iMac J457", link "Headphone Jack" (1 of 1), i2s@238400000
  cluster 2 of 6, dma-controller@238200000 channels 8 and 9 of 24,
  interrupt output 1 (AIC 626), iommu@235004000 stream 2,
  clock-controller@23b044000 channel 2 of 5 from 900000000 Hz, tip sense
  inverted`.

What Linux' drivers (GPL) were read for, not copied from: the order the
hardware wants (the NCO before the cluster's power domain, which is
clocked from it; a serializer reset with its sync parked before its DMA
starts, and 100 µs after; the codec's PLL only while its amplifier or ADC
is powered; the codec onto the bit clock only once that runs, and back to
its oscillator before it stops).

**The speakers: never.** Their SSM3515 amplifiers can destroy them without
a model of the voice coils' temperature (Linux leaves them off on this
Mac too, see `state/remaining-hardware.md` 9). The driver binds only to the
"cirrus,cs42l83" I2C device, writes to no other, and refuses a device tree
in which the jack's I2S cluster also appears in another link of the sound
node (the host test has such trees).

It is in every arm64 image and does nothing unless
`/boot/home/config/settings/kernel/drivers/apple_audio` says `enable true`;
the I2C driver has to be on too (`apple_i2c`, its own `enable true`). The
media server, which plays through it, is in the full image only:

	enable true
	trace true             # every codec register written, every start and stop
	interrupt false        # the jack looked at every poll_interval ms only
	poll_interval 2000
	volume -30             # the headphones' volume at the start, dB (0 to -62)
	capture true           # the headset microphone as an input
	headset omtp           # its plug, if not Apple's (ctia)

`APPLE_LAB_AUDIO = 1 ;` (with `APPLE_LAB_I2C = 1 ;`) gives a lab image
`tools/apple-silicon/apple_audio.settings`: the first three lines and
`volume -30`. It publishes `/dev/audio/hmulti/apple/0`, "Headphones": 48
kHz, two channels, 24 bits in 32 bit words, volume (0 to -62 dB) and mute
in the mixer; with capture, two input channels (the microphone on both) and
its gain (-12 to +32 dB).

### Test steps

As a hypervisor guest first. The full image, because of the media server:

	# UserBuildConfig: APPLE_LAB_I2C = 1 ; APPLE_LAB_AUDIO = 1 ;
	jam -q @apple-airos build         # in m1imac/build-airos
	(the image to the stick or the SSD as LAB.md's "The full image" says)
	tools/lab.sh run
	tools/lab.sh log 'apple_audio|apple dart|apple pmgr|apple_i2c'

1. **It attaches, nothing plays.** Expected, in order: `apple_audio:
   codec@48: "iMac J457", link "Headphone Jack": I2S cluster 2, DMA
   channels 8 and 9, clock 2 from 900000000 Hz`; `cluster 2: clock status
   ..., NCO channel 2: control ...` (what Apple's boot loader left: logged
   before anything is written); `DMA controller: channels 8 (out) and 9
   (in), interrupt output 1 on vector 658, FIFO memory N and M bytes,
   translated by its IOMMU` (or "IOMMU bypassed": then the DART was busy,
   which is a finding); `codec: CS42L83 revision 0x.., the headphone jack
   is empty` (or "in use"). No `FAULT` of the DART, no SError. A line
   `not used: ...` says what was missing; then nothing was written.
   `lab.sh sh 'ls -l /dev/audio/hmulti/apple'`. Linux for comparison:
   `lab.sh fed 'cat /proc/asound/cards; amixer -c 0 contents | head -40'`.
2. **The jack** (someone at the Mac, or `trace` and a look later): plug
   headphones in and out: `headphone jack: something plugged in` and
   `... empty` within the debounce (about a second). Then with the
   interrupt (comment `interrupt false` out, restart): the same, and no
   `Disabling unhandled io interrupt`.
3. **Playback** (someone with headphones on, the volume low):

	tools/lab.sh sh 'desklink --audio-devices'        # the node of "Headphones"
	tools/lab.sh sh 'desklink --audio-output=<node>'
	tools/lab.sh sh 'beep'
	# a music file copied over (scp: the full image has OpenSSH):
	tools/lab.sh sh '/boot/system/apps/MediaPlayer /boot/home/test.wav &'

   `trace` shows `clocks: NCO divider ..., increments 2880000 and -192000
   (3072000 Hz)`, `codec: started from the bit clock (PLL locked)`,
   `started: 1024 frames a buffer`, and no `no buffer finished for 0.5 s`.
   Listen for: the right pitch (wrong: the clock), left and right the
   right way round (a file with sound on the left only), no crackle (the
   buffers' memory type, the DMA), no click at start and stop. The mixer
   (Media preferences, or the Deskbar's volume) changes the volume in 1 dB
   steps; mute mutes. Pull the plug while it plays: nothing breaks.
4. **Capture** (`capture true`, a headset with a microphone): the input
   "Headphones" in Media preferences, its level meter moves when one
   speaks; record with SoundRecorder and play it back.
   `headset omtp` if the level stays at nothing (a plug of the other kind).

### Assumed, not verified

1. **The clock.** The NCO's arithmetic is OpenBSD's and m1n1's (the host
   test checks that 3.072 MHz comes back from its own setting); the
   reference clock is 900 MHz ("clock-ref-nco"); the bit clock is the
   NCO's output divided by one (`MCLK_CONF` 1).
2. **The frame.** The cluster's frame sync is high for the first 32 bit
   clocks and low for the next 32, the transmitter changes data with the
   polarity bit clear and one bit clock after the edge (Linux' "I2S,
   inverted bit clock and frame" for this link, which it states as the
   only one this controller does as a clock provider). The codec takes the
   same with its frame sync and clock polarity inverted, 50/50 frames, a
   delay of one bit clock, the left sample in the low half (its sense). A
   swapped left and right means the codec's channel positions; noise means
   the bit clock polarity.
3. **The DMA adapter** gets "pad 0" (the Media Kit's 32 bit samples go out
   whole, the codec takes the upper 24) and two channels; Linux writes the
   same fields with the pad of its own formats. 16 bit samples are not
   offered: OpenBSD and Linux disagree on how they go.
4. **The DMA controller**: a share of the FIFO memory (the first 2 KiB
   block of each direction) is given to the channel, as Linux does (OpenBSD
   does not, and plays); frames of two words; FIFO limits as both
   references set them. Two descriptors are queued at a time, one for each
   buffer; every finished one interrupts.
5. **Memory**: the buffers are write-combining (uncached) for the CPU, as
   Linux has them, so nothing depends on whether the controller's reads
   see the CPU's caches. The DART translates the stream (it is reset when
   the driver starts: nothing else in air/OS uses the SIO DART, and m1n1
   and macOS's boot loader leave it alone, assumed).
6. **The reset and power.** The audio block's power domain ("audio_p",
   the MCA's first) is reset once at the start, which also resets the DMA
   controller (both name it); the cluster's domain comes up only after its
   NCO channel runs.
7. **The codec's reset line** (pin 11 of `pinctrl@23d1f0000`) runs the codec
   when high and holds it in reset when low: the binding's flag says active
   high and m1n1 writes 0, then 1. Its identity: 0x42, 0xa8, 0x3x in the
   three ID registers.
8. **The codec's PLL** for a 3.072 MHz bit clock: the data sheet's table
   (×62.5, ÷16: 12 MHz internal), locked within 10 ms; the sample rate
   converters set for rates up to 48 kHz.
9. **The tip sense**: inverted as "cirrus,ts-inv" says; the plug status
   register's bits 2 and 3 both set is "plugged", neither is "empty". Its
   interrupt pin (183 of `pinctrl@23c100000`, low while an event waits) is
   in group 0, which the USB-C port controllers' pin shares; each handler
   asks for its own pin.
10. **The microphone** (with `capture true` only): the switches of a CTIA
    plug (Apple's) or OMTP, the headset bias and its short-circuit sense,
    the ADC on both slots, as m1n1's recording does; the receiver is
    serializer A of the cluster (m1n1 records with it; Linux uses B).
    No headset type detection, no buttons.

## The built-in microphones

`src/add-ons/kernel/drivers/audio/apple_aop` drives the three microphones
through the always-on processor (AOP; BOOT.md "The always-on processor"):
it starts the coprocessor, its AFK endpoints
(`drivers/common/apple/apple_afk.cpp`) and its audio service, and takes the
samples from the AOP's audio DMA controller. Written after Linux'
`aop.rs` and `aop_audio.rs` ("GPL-2.0-only OR MIT", used under MIT; copies
in `/mnt/HaikuWork/refs/linux-mit/aop`) and m1n1's `fw/aop`, `fw/afk` and
`experiments/aop_audio.py` (MIT). Nothing here touches the I2S
controllers, so never the speakers.

Since 2026-12-02 (the light sensor) the AOP is a module,
`generic/apple_aop` (`src/add-ons/kernel/generic/apple_aop`, interface
`drivers/common/apple/apple_aop_module.h`): it starts the coprocessor
when it is first asked for, once, and stays loaded. Two thin legacy
drivers publish its services: `apple_aop_audio` (`drivers/dev/audio/
hmulti`, loaded when the media add-on server looks into
`/dev/audio/hmulti` at its start, or `ls /dev/audio/hmulti`) and
`apple_aop_als` (`drivers/dev/sensor`, next section). Why a module: the
device file system reloads an idle legacy driver whenever it finds it in
a second directory, and a quiesced AOP cannot be started a second time
(seen: one driver linked into both directories was reloaded at boot, and
the second start failed with "its DART: Device/File/Resource busy"). All
of it is on in every arm64 image unless
`/boot/home/config/settings/kernel/drivers/apple_aop` says otherwise:

	enable false           # leave the AOP alone
	microphones false      # leave out the microphones
	light_sensor false     # leave out the light sensor
	trace true             # the firmware's log, every AFK message and call
	gain 20                # dB at the start, 0 to 60 (the mixer changes it)

It publishes `/dev/audio/hmulti/apple_aop/0`, "Built-in microphones": an
input of three channels (left, centre, right of one bus: one output of
three channels in the Media Kit; which microphone is where is not known),
48 kHz, 32 bit integers, and a "Gain" in the mixer. The microphones are
powered from the first buffer exchange until the client stops the device,
the last one closes it, or two seconds pass without an exchange; and at
restart. `APPLE_LAB_MICS = 1 ;` gives a lab image
`tools/apple-silicon/apple_aop.settings` (`trace true`) and `hmulti_record`
in `~/config/non-packaged/bin`.

### Test steps

	# build-hw/UserBuildConfig: APPLE_LAB_MICS = 1 ;
	jam -q -j20 kernel_arm64 haiku_loader.efi airos-apple-boot-archive
	jam -q -j20 @minimum-apple build
	tools/lab.sh stick build-hw/airos-apple-minimum.image
	LAB_BUILD=/mnt/HaikuWork/m1imac/build-hw tools/lab.sh run
	tools/lab.sh sh 'ls /dev/audio/hmulti'           # loads the driver
	tools/lab.sh log 'apple_aop|apple afk|apple dart: 0x24a|FAULT'
	tools/lab.sh sh 'hmulti_record -t 5 -s'          # statistics only
	tools/lab.sh sh 'hmulti_record -t 6 -g 0 /boot/home/aop.wav'
	tools/mcp-fetch.py /boot/home/aop.wav run/mic/aop.wav    # (m1imac/tools)
	tools/micstats.py run/mic/aop.wav                # per channel: RMS, bands, correlation

Pass: `boot argument EC0p: 0x0 -> 0x20000` (and `nCal`, `alig`, `AOPt`),
`RTKit up`, `8 AFK endpoints started, 8 running; the audio service is on
endpoint 0x27`, the firmware's log as in `state/ref/fedora-dmesg.txt`
518-534 and 878-879, `attach pdm0/hpai/lpai`, `lpai channels`, `PDM
configuration`, `decimator` each answered `0x0`, `the microphones' state is
"idle"`, `ready`. When recording: `"pw1 "`, `"pwrd"`, `the microphones are
on`, and at the end `the microphones are off (...): N buffers ..., 0
overruns, 0 ring errors`. `hmulti_record` prints the rate by the driver's
clock and by the wall clock (48000 Hz +- a few) and each channel's level.
No DART fault. Through the Media Kit (full image): `media_client record 6
/boot/home/mk.wav` records the system's audio input ("Built-in
microphones" when no headset microphone is on: `desklink
--audio-devices`). Recordings of the room stay in `run/mic` and are
deleted once their statistics are kept (`micstats.py --json`).

Linux for comparison (Fedora): `sudo arecord -D hw:0,0 -c 3 -r 48000 -f
FLOAT_LE -d 5 /tmp/x.wav` (card "AppleJ457HPAI"; as a user arecord finds
no card).

**What was seen (2026-12-02, the lab's quiet room, gain 0 dB, the first
0.5 s left out: the microphones settle):**

| | air/OS, guest | Linux |
| --- | --- | --- |
| idle, RMS per channel | -88.5, -88.5, -84.9 dBFS | -88.7, -88.6, -85.0 dBFS |
| idle, 1 to 4 kHz | -115.3, -115.3, -112.8 dBFS | -116.0, -116.2, -114.5 dBFS |
| 8 busy threads, 3 min (fan 7000 rpm), 1 to 4 kHz | -109.6, -109.9, -104.3 dBFS | -110.6, -110.9, -105.5 dBFS |
| correlation between channels | 0.96 to 0.97 | 0.96 to 0.97 |
| rate | 48000.2 Hz (driver), 47999.4 Hz (wall) | 48000 Hz |

Natively from the SSD (full image, Media Kit, +20 dB): 48000.1 Hz by the
buffers' time stamps, -67.9, -67.9, -64.3 dBFS (the guest's levels plus
20 dB). Again after the move into the module (2026-12-02, 16:56, light
sensor running too): -68.8, -68.8, -65.1 dBFS, correlation 0.96 to 0.97,
283 buffers in 6.04 s, 0 overruns (`run/mic/air-native-mediakit-gain20-
als.stats.json`); as a guest with `hmulti_record` and the light sensor
open: 47999.5 Hz, 0 buffers missed. The statistics are in `run/mic/*.stats.json`; the fan script is
`run/mic/fan.sh`, Linux' `run/mic/linux-fan.sh`. Most of the room's
energy is below 100 Hz (-94 dBFS); the fan shows between 1 and 12 kHz.

### Not seen, and how

1. **Speech.** Nobody has spoken near the Mac: someone saying something
   while `media_client record 5 /boot/home/x.wav` runs should give peaks
   far above the room's (and SoundRecorder plays it back).
2. **Which microphone is which.** Tapping near each one in turn while
   recording.
3. **Restart while a long recording runs in the Media Kit**: the shutdown
   hook switches them off; tried with `hmulti_record` only.
4. **The driver unloaded and loaded again** (a new driver file): the
   endpoints are shut down and RTKit quiesced, then started again without
   patching the boot arguments. Not tried.

### Assumed, not verified

1. **Coherent memory**: the AFK rings are ordinary cached memory with
   barriers, as the display coprocessor's shared memory is (the AOP's node
   is not "dma-coherent"; nothing went wrong). The DMA buffers are
   uncached.
2. **Frames of four words** for three channels (Linux' "port window" 4):
   the channels kept their levels over minutes, nothing rotated.
3. **The other services** (voice trigger, wake hint) are started but
   asked for nothing; their reports would be read and dropped.

## The ambient light sensor

The M1 iMac's light sensor (an ST VD6286; the firmware calls it
"Redbird") is driven by the AOP's firmware: its service "als" (endpoint
0x24) sends a report every 200 ms once it has its calibration and an
interval. `src/add-ons/kernel/generic/apple_aop/aop_als.cpp` asks the
service for the sensor's name (EPIC subtype 0x0a, property 0x0f), takes
the place of the lux in a report from it (VD6286: a float at 0x28; the
CT720 of other Macs: 0x1d), and on the first open sends the calibration
(subtype 0x04, property 0x0b) and the interval (property 0, 200000 us;
0 when the last reader closes). References: Linux' `aop_als.rs` and
`aop_sensors.rs` ("GPL-2.0-only OR MIT", used under MIT; copies in
`/mnt/HaikuWork/refs/linux-mit/aop`), m1n1's `experiments/aop_als.py`
and `fw/aop/ipc.py` (MIT).

`apple_aop_als` publishes `/dev/sensor/apple_als/0`, which reads as
`acpi_als`' devices do: the illuminance in lux, a whole number (cut, as
Linux' IIO device gives it), and a new line. The sensor runs while the
device is open; the first read after it was switched on waits for the
first report (up to 2 s):

	cat /dev/sensor/apple_als/0                 # on, one report, off
	exec 3</dev/sensor/apple_als/0              # kept on, for a series
	cat /dev/sensor/apple_als/0; exec 3<&-

**The calibration is Apple's data** (`aop-als-cal.bin`, 193 bytes on the
lab Mac): never in the tree or an image. It is in the Mac's vendor
firmware archive as `apple/aop-als-cal.bin`, and `apple_firmware_import`
installs it into `.../data/firmware/apple_aop/` ("The firmware
importer"). Without it the firmware switches the sensor on and sends no
report at all (seen on the lab Mac: "Device not ready" after 2 s, 0
reports); the device then cannot be opened ("Device not ready" at once,
the syslog says why), and the file is looked for again at every open: no
restart is needed once the importer has run.

### Test steps

	tools/lab.sh ash 'cat /dev/sensor/apple_als/0'
	tools/lab.sh alog 'light sensor|apple_firmware_import'
	tools/lab.sh fed 'cat /sys/bus/iio/devices/iio:device0/in_illuminance_input'   # Linux
	run/als/linux-als.sh                        # Linux: lux at panel levels (copy to Fedora)

Pass: `light sensor: "Redbird" (ST VD6286) on endpoint 0x24, ..., lux at
0x28 of its reports`, then at the first open `calibration sent (..., 193
bytes), the firmware answers 0x0` and `light sensor on: a report every
200 ms`; readings within the daylight's own change of Linux' a minute
before or after. With `trace true` the first report is logged whole (122
bytes, starting `ec`; the float at 0x28).

**What was seen (2026-12-02, the lab's room in the afternoon, daylight
through clouds):**

| Time (AEDT) | Linux | air/OS |
| --- | --- | --- |
| 16:46:47 / 16:48:05 | 1013 | 1010, 1007 (guest) |
| 16:54:29 / 16:55:29 | 831 (falling 0.5 lux/s) | 808 (native) |
| 17:15:54 / 17:16:49 | 731 | 754 (native, falling 0.5 lux/s) |
| 17:28:58 / 17:30:11 | 413 (falling) | 383 (native) |
| 17:30:30 / 17:31:26 | 385 | 377 (native) |

Over the afternoon the readings went from 1440 (17:07, sun) to 377
(17:30) in both systems. The panel's own light did not move them: Linux
at 509, 140 and 4 nits and with the backlight off read 940 to 960 lux, a
steady rise of 0.5 lux/s through all levels; air/OS as a guest with
`apple_dcp` at 509, 140 and 4 nits 832 to 826, the same fall as before
and after. The sensor does not see the panel. Microphones and sensor run
together (above). A guest's and a native start behave the same.

### Not seen, and how

1. **Darkness.** Readings at night, and a hand over the sensor (someone
   at the Mac), against Linux.
2. **Other Macs** with the CT720 ("FireFish2", offset 0x1d from Linux):
   untested; an unknown sensor name leaves the device out.
3. **Automatic brightness**: since 2026-12-05 the power daemon's
   (next section).

### Automatic brightness (2026-12-05)

`src/servers/power/ambient_brightness.cpp`, in the power daemon, which
already owns the brightness policy (dimming on battery). Off by default,
as on every air/OS machine; "Adjust the brightness to the room's light"
under the Screen preferences' brightness slider (shown where a light
sensor exists; also in the Power preferences, x86 only) writes
`auto_brightness true` into `~/config/settings/system/power`.

- It keeps the first sensor open (`/dev/sensor/apple_als/0`, else
  `/dev/sensor/acpi_als/<n>`), reads it every second, smooths
  log10(lux + 1) (2 s brighter, 6 s darker) and moves the display only
  when that changed by more than log10(1.25) since it was last set, in
  steps of 0.02 every 50 ms. Level = 0.15 + 0.22 log10(lux + 1), at
  least 0.05, at most the battery limit on battery.
- A level that differs from what it set last is the user's (Screen
  preferences, keys, `screenmode -b`): the difference becomes an offset
  to the mapping, saved in `~/config/settings/system/auto_brightness`,
  and the display stays put until the light changes again.
- Paused while the machine sleeps (the sensor closed before the sleep)
  and while the display is off (DPMS).
- `auto_brightness_sensor <file>` in the settings reads the lux from a
  file instead: the test without changing the room's light.

	printf "auto_brightness true\nauto_brightness_sensor /boot/home/lux\n" > ~/config/settings/system/power
	echo 100 > ~/lux; sleep 5; screenmode -B          # 0.58 or so
	screenmode -b 0.35; echo 1000 > ~/lux; sleep 5; screenmode -B   # 0.56: the offset kept

Seen on the lab iMac (2026-12-05): 0 lux -> 0.15 within a second, 100
lux -> 0.58 over about 8 s, a manual 0.35 kept (offset -0.24) and kept
at 115 lux, 1000 lux -> 0.56, 0 lux -> 0.05; with the real sensor (0
lux at night) switched on at 0.6 it went to 0.70 (0.15 + the saved
offset 0.55); switched off, `screenmode -b` stays where it is put.

## The panel's backlight (display coprocessor)

`src/add-ons/kernel/drivers/graphics/apple_dcp` sets the built-in panel's
brightness and switches its backlight off and on through the display
coprocessor (DCP), whose firmware runs Apple's IOMobileFramebuffer: a swap
that changes no layer and carries the backlight's value. The picture stays
the boot frame buffer, which the frame buffer driver draws on as before.
The design and its references are in `state/dcp-display-plan.md`; what it
got wrong is in BOOT.md ("The display coprocessor").

It is a legacy driver in every arm64 image (`drivers/dev/panel`), loaded
when the frame buffer accelerant looks into `/dev/panel` at the app_server's
start, and does nothing unless
`/boot/home/config/settings/kernel/drivers/apple_dcp` says `enable true`
(`trace true` logs every call and callback once, `mode_set false` leaves out
the `set_digital_out_mode` Linux sends). It attaches only to a DCP node
with a `panel` and `apple,firmware-compat` 13.5.0. `APPLE_LAB_DCP = 1 ;`
gives a lab image `tools/apple-silicon/apple_dcp.settings` (both lines on).
It is not a boot module: the system's settings count, also in a start
from memory.

What it publishes: `/dev/panel/apple_dcp` (`panel_control.h`: brightness 0
to 1, power). The accelerant turns that into `B_GET/SET_BRIGHTNESS` (so
`screenmode -b`, the Screen preferences' slider, the brightness keys'
shortcuts and the level the app_server restores at its start) and DPMS
(every "off" state is the backlight off). The slider's 0 to 1 is 4 to 509
nits along a square (0.5 is 130 nits); nothing ever switches the backlight
off but DPMS.

### Test steps

As a hypervisor guest first (a console):

	# build-hw/UserBuildConfig: APPLE_LAB_DCP = 1 ;
	jam -q -j20 haiku_loader.efi airos-apple-boot-archive
	jam -q -j20 @minimum-apple build
	tools/lab.sh stick build-hw/airos-apple-minimum.image
	LAB_BUILD=/mnt/HaikuWork/m1imac/build-hw tools/lab.sh run
	tools/lab.sh log 'apple_dcp|apple dart: 0x231|PANIC|FAULT'

Pass, in order: the device tree line (`mailbox ... (vector 462), 7 register
ranges, bandwidth 0x23b738014/0x23bc3c000, clock 533333328 Hz, panel up to
509 nits`), both DARTs `adopted ... window 0xf0000000 to 0xfbffffff is free`,
`RTKit awake`, `endpoint 1 brought its own buffer at 0xf00267000 ...
mapped`, `IOMobileFramebuffer initialized`, the firmware's log as in
`state/ref/fedora-dmesg.txt` 544-575 (with `Using Legacy, scratch
23b738014`), `started in N ms`, `main display: 1, brightness 140 nits`,
`ready`. No `FAULT`, no `the firmware has crashed`, no callback "unknown".

	tools/lab.sh ash 'screenmode -B'               # 0.519: 140 nits
	tools/lab.sh ash 'screenmode -b 1'; tools/lab.sh watts
	tools/lab.sh ash 'cat /dev/power/apple_smc/sensors'   # PSTR
	tools/dcp-levels.sh                            # five levels, plug and SMC

`dpms` is only in the full image; for the minimum one copy
`objects/haiku/arm64/release/bin/dpms` over with `mcp file_put`. The layer
registers through the hypervisor (`lab.sh hv break`, then `lab.sh hv cmd
"print(hex(p.read32(0x230050054)), hex(p.read32(0x230051018)))"`, `lab.sh hv
cmd cont`; the answer is in the Pi's `log/hv.log`): 0x13f4000 both, the
boot frame buffer. Restart with the catcher running (stopping it stops the
guest's serial log too): `apple_dcp: quiesced: No error` before
`apple_smc: restart`.

**What was seen (2026-12-02):** the SMC's system power (PSTR, after 14 s)
and the plug:

| Level | Linux (Fedora) | air/OS, guest | air/OS, native |
| --- | --- | --- | --- |
| 509 nits | 41.2 W, 47 W | 41.7 W, 47 W | 41.2 W |
| 300 nits | 29.9 W, 35 W | 30.4 W, 35 W | 30.2 W, 35 W |
| 140 nits (the boot level) | 19.9 W, 23 W | 20.3 W, 24 W | 20.0 W, 23-24 W |
| 50 nits | 15.1 W, 19 W | 15.7 W, 19 W | 15.2 W |
| dimmest (Linux 2, air/OS 4 nits) | 12.2 W, 14 W | 13.2 W, 15 W | 13.2 W, 15 W |
| backlight off | 12.4 W, 14 W | 13.0 to 13.3 W, 15 W | 12.9 W, 15 W |

Linux was measured at its login screen (`/sys/class/backlight/apple-panel-bl`,
`tools/dcp-linux-levels.sh`). The level set before a restart came back at the
next start (50 nits: `swap 17: backlight on, 50 nits` right after `ready`),
and `shutdown -r` came back natively and as a guest. Before any code, the
same sequence ran from m1n1's proxy (`tools/pi/dcp_bl.py`, after m1n1's
`experiments/dcp.py`; `lab.sh fresh; lab.sh sync; lab.sh py -u
tools/dcp_bl.py --scan 300 off 140`): 17, 29, 9 and 17 W at the plug, the
layer registers unchanged.

### Not seen, and how

1. **The picture: seen 2026-12-04.** The owner watched the panel go from
   9 to 509 nits and back with `screenmode -b`, black with `dpms off` and
   back with `dpms on`, follow the Screen preferences' slider and the
   keyboard's brightness keys, on the full image. The driver is on by
   default since (`enable false` turns it off).
2. **The screen saver's DPMS** has not been watched.
4. **Firmware other than 13.5** (a Mac whose macOS stub was made with
   another version): the driver does not attach.
5. **A crash of the coprocessor** after the start (seen once, from a call
   with a wrong length, while starting): the crash report goes to the
   syslog and the driver stops talking to it; the picture then was not
   checked. A restart brings everything back.

### Assumed, not verified

1. Answers to callbacks are Linux' (13.3/13.5 table) where m1n1's model
   and Linux differ (D100 calls A374, D206/D207 call A131/A132, D401 is
   "none"); none came back as unknown on this firmware.
2. The display DART's "piodma" stream gets the D451 buffers at the
   coprocessor's device addresses, as Linux maps them (four buffers, no
   fault).
3. Buffers given to the coprocessor are never taken back: D454 is answered
   "done" and nothing is freed while it runs.
4. The mailbox's "recv-not-empty" interrupt (AIC 430, vector 462) is a
   level that drops once the words are read; the driver's thread is woken
   by it and otherwise waits a second at a time.

## The built-in camera

`src/add-ons/kernel/drivers/video/apple_isp` drives the image signal
processor (ISP, "apple,t8103-isp") and the Sony IMX364 behind it. The ISP
is a coprocessor whose firmware Apple's boot loader has loaded
("pre-loaded"), but not an RTKit one: the driver starts it through three
handshakes in its "GPIO" words, and then both sides talk through rings of
64-byte messages in memory (BOOT.md "The image signal processor").
Everything happens only while frames are wanted: `APPLE_ISP_START` powers
the ISP (14 power domains), sets up its three DARTs (one table for all
three, from device address 0, where the firmware is), boots the firmware,
sends the channel's configuration and hands over buffers; `APPLE_ISP_STOP`
undoes all of it, the domains go off again. It is on in every arm64 image
and attaches only to firmware 13.5.0 (`apple,firmware-compat`) and to a
node whose firmware memory the boot loaders reserved. In
`/boot/home/config/settings/kernel/drivers/apple_isp`:

	enable false           # leave the camera alone
	trace true             # the firmware's log and every command
	buffers 4              # frame buffers given to the firmware (2 to 8)

`/dev/video/apple_isp/0` (`headers/private/drivers/apple_isp.h`):
`APPLE_ISP_GET_INFO` (sensor, module, the device tree's eight presets;
starts the firmware once, for 200 ms, the first time), `APPLE_ISP_START`
(a preset), `APPLE_ISP_READ_FRAME` (the newest frame, NV12, Rec. 709,
limited range; older ones that nobody read go back to the firmware),
`APPLE_ISP_STOP`, `APPLE_ISP_GET_STATS`. The Media Kit gets it through the
`usb_webcam` add-on (`addons/apple_isp`, a camera that is not on USB:
`CamRoster::AddPlatformCameras()` at the add-on's start): a node "Built-in
camera" that gives B_RGB32 at whatever size the consumer asks for, from the
smallest preset that is at least as large and of the closest aspect.
Nobody has looked at the camera's green light yet.

**The sensor's calibration** ("setfile") is Apple's data:
`apple_firmware_import` installs the camera files of the vendor firmware
archive (`apple/isp_*.dat`, six on the lab Mac, 14 to 44 KiB) into
`.../data/firmware/apple_isp/` (stamp version 3; a Mac imported with an
earlier version imports once more). For the IMX364 the driver loads
`isp_8720_01XX.dat`, else `isp_8723_01XX.dat` (the archive has both; Linux
takes the first too), after checking that the file starts with its
module's number, without its zero padding (13996 of 14016 bytes, the
length Linux sends). Without it the camera works with wrong colours (U 151,
V 114 where 123, 132 are right) and the syslog says why.

`APPLE_LAB_CAMERA = 1 ;` gives a lab image the settings file (`enable
true`, a place for `trace true`) and `isp_grab` in `~/config/non-packaged/bin`.

### Test steps

	tools/lab.sh ash 'isp_grab -n 0'           # what the driver found
	tools/lab.sh ash 'isp_grab -n 150'         # 1080p, 5 s: rate, delay, statistics
	tools/lab.sh ash 'for p in 0 1 2 3 4 5 6 7; do isp_grab -q -p $p -n 60; done'
	tools/lab.sh alog 'apple_isp|FAULT'
	run/isp/air-power.sh                        # on the Mac: PSTR idle, streaming, after
	tools/lab.sh fed 'sudo bash /tmp/linux-ref.sh 1920 1080 150'   # Linux (run/isp/linux-ref.sh)

`isp_grab` (`src/bin/isp_grab`) prints the sensor and presets, the start's
time, each frame's rate by its time stamps, the delay from a finished frame
to its reader, and for the first, middle and last frame the mean and
variance of Y, U and V and a checksum; `-o file.ppm -s 8` keeps the last
frame downscaled (the one picture kept in the lab: `run/isp/
isp-test-240x135.png`). Pass: `found sensor 364 DNM21840Q6YNCH22U`,
`calibration isp_8720_01XX.dat (0x87200103, 13996 of 14016 bytes)`, frames
at 15 to 30 fps (the auto exposure's range), no dropped frames, no DART
`FAULT`. The Media Kit: `camgrab 640 480 5` from the UVC work
(`docs/x399-workstation/tests/camgrab.cpp`, cross-built for arm64 against
the build directory's `libbe.so`/`libmedia.so`, copied over with
`tools/mcp-put.py`) prints `connected: 640x480, 30 per second, "Built-in
camera"` and the frames' rate.

**What was seen (2026-12-02, M1 iMac, the lab's room):**

| | air/OS | Linux |
| --- | --- | --- |
| sensor | 364, module DNM21840Q6YNCH22U, 1 channel | the same (`found sensor 364 DNM21840Q6YNCH22U on ch 0`) |
| firmware up (reset to the third handshake) | 28 to 45 ms | about 9 ms (its log) |
| start to first frame (1080p) | 265 to 290 ms | about 140 ms from the reset to its first buffer list |
| 1080p, daylight (guest, 19:41) | 29.992 to 29.998 fps | 30.00 fps (19:08) |
| 1080p, dusk (native, 19:55 / 19:58) | 24.0 to 24.2 fps, every preset the same | 20.2 fps |
| 1080p, night (native, the final image, 20:07) | 15.4 fps (the exposure's lower limit); Media Kit at 1280x720 15.6 | |
| frame 75, daylight: Y, U, V means | 118.4, 123.2, 132.1 | 120.3, 123.3, 132.5 |
| frame 75, dusk | 113.8, 127.7, 128.6 | 110.6, 128.6, 127.2 |
| finished frame to its reader (1080p) | 0.46 ms mean, 1.1 ms max | |
| SMC system power: idle, 1080p streaming, after | 19.55, 20.10, 19.54 W | 19.7, 20.47, 19.7 W (30 fps) |
| the plug | 23 W in all three | 23 to 24 W |
| memory the firmware asks for | 143 MiB at 1080p, 133 MiB at 640x480 | |

The rate is the auto exposure's: the driver asks for 15 to 30 frames a
second, as Linux does, and in a dim room the firmware takes longer
exposures. Natively 20 sessions in a row (each preset) left no area and no
memory behind, and `shutdown -r` while streaming came back to Fedora. The
full image with default settings (no settings file) has the camera from
its first boot: the importer's files, the driver, "Built-in camera" in the
Media Kit. In an arm64 QEMU (`qemu-image-test.sh`, no Apple hardware) the
same image publishes no camera, logs nothing of `apple_isp`, and the media
add-on server runs with `usb_webcam` loaded. The 14 reference ranges of
the SSD outside the air/OS partition hashed as before afterwards.

### Not seen, and how

1. **A person in front of it.** The test frame shows the room right; faces,
   motion and the light going on and off (the exposure's response) want
   someone at the Mac, with CodyCam or a browser's camera page.
2. **Other Macs and other firmware.** The driver refuses anything but 13.5;
   other sensors (the laptops' IMX248, IMX558) have their calibration
   files listed but have never run.
3. **Days of streaming, and sleep.** The longest run was 900 frames.
4. **The firmware's other features** (face detection, other output
   formats, the second scaler of later SoCs): not asked for.

### Assumed, not verified

1. **The DART's address filter (DAPF)** is m1n1's to set up: it does at
   every kernel boot (`dapf_init_all()`), and without it the firmware never
   reaches its first handshake (seen from m1n1's proxy, where m1n1 has not
   booted a kernel: coprocessor status 0x28, no fault). The driver says
   so when that handshake does not come.
2. **The ISP's DMA is not coherent**: everything shared is write combining
   for the CPU, except the frame buffers, which are cached, written back
   when allocated and invalidated before each read (a frame copied out of
   write-combining memory took 15 ms; now 0.46 ms).
3. **Buffer lists in memory of their own**: each slot of the channel
   `BUF_H2T` has its own list, and a slot is used again only once it was
   answered, so the driver never waits for the firmware's answer when it
   hands buffers back (Linux sends them from the command buffer and
   waits).
4. **The firmware's memory requests are kept until it stops** (it uses
   some of what it "frees", as Linux notes too).
5. **The main power domain ("isp_sys") goes off with the others** at the
   end of a session; the DARTs are in it and are set up anew each time.

## Sleep (suspend to idle)

These Macs have no firmware sleep state (no PSCI). They sleep as Linux and
OpenBSD let them: user land stands still, the devices are suspended, the
backlight is off and every core waits in deep WFI until a wake event.
`src/system/kernel/arch/arm64/arch_s2idle.cpp` is the arm64 half of the
fork's suspend to idle (the x86 half, ACPI LPS0 and the SCI, is
untouched); the device manager's suspend and power hooks are the same as
on x86. How it works, and what was not obvious, is in BOOT.md ("Sleep").

- **Wake sources.** The power button: a notification of the system
  management controller, which `apple_smc` otherwise polls every 100 ms.
  For the sleep the module switches on the SMC mailbox's "recv-not-empty"
  interrupt (vector 435), which wakes the boot CPU; the sleeping thread
  takes the message and `apple_smc_button` reports a press as the wake
  event. And a timeout (the core's timer keeps running in deep WFI), also
  as a time of day: `systemsleep -u 07:30` (there is no alarm in the SMC's
  clock to set; the timer is what wakes it). And a USB keyboard, by
  remote wake-up (since 2026-12-03, below: "A USB keyboard wakes the
  Mac"; the key press itself is the owner's test). No network wake.
- **What sleeps.** The display (DPMS off: the backlight, through
  `apple_dcp`, which is off by default; without it the backlight stays
  on), the USB controllers (ports in U3, halted, or left running when a
  keyboard is behind a port, so that it can wake the Mac; on Apple Silicon also
  with a disk on the bus: `idle_suspend_disks`, below), the network interfaces (down, up again afterwards: Wi-Fi
  joins again about 2 s after the wake), every core (the boot CPU in deep
  WFI with all others disabled), and the power domains of four blocks
  nobody uses (`apple_smc`: the second display coprocessor, the neural
  engine, the on-chip logic analyser; on again after the sleep). Behind
  settings that are off by default: the **display pipe powered off**
  (`apple_dcp`, `sleep_power_off true`: 10.9 W down to 2.9 W, the step
  that matters) and the SSD's controller asleep (`apple_nvme`,
  `sleep_suspend true`, with `sleep_power_off true` its power domains
  too: 0.04 W). Bluetooth, the AOP, the GPU and the display coprocessor
  itself stay as they are, idle.
- **On request only, and off by default.** `systemsleep` and "Sleep" in
  the Deskbar's Shutdown menu ask power_daemon, which does it only with
  `sleep_on_request true` in `~/config/settings/system/power` (and a
  platform that can wake: the button's driver loaded). Nobody has yet
  pressed the button in a sleep (no one at the Mac): its interrupt was
  shown to end the sleep (below), the button's own notification not.
  Nothing puts the Mac to sleep by itself (no idle timeout).

Commands (on the Mac; the network goes down while it sleeps, so start a
sleep with `mcp run_start` and read its output afterwards):

	systemsleep -q                 # may it sleep on request?
	systemsleep [-t <seconds>]     # through power_daemon: display, network, sleep
	systemsleep -u 07:30           # ... until a time (HH:MM[:SS], +<seconds>, Unix time)
	systemsleep -k -t 30 -f 0x200  # through the kernel only (flags: arch_suspend.h)
	systemsleep -k -t 60 -K 5000 -f 0x800   # test: the SMC's answer, through its
	                               # interrupt alone, ends the sleep 5 s in
	systemsleep --trace            # the kernel's trace of the last sleep

`sleep_statistics true` in the power settings (or `-f 0x200` with `-k`)
has the kernel read the SMC's system power (PSTR) every 5 s in the sleep,
which is the only way to see it: nothing else runs then. The syslog gets
`s2idle: woke up (...)` with the wake-ups of the boot CPU and `device
interrupts in the sleep (vector: count)`. `state/s2idle/s2idle-power.sh`
measures awake, backlight off, asleep and awake again in one go.

**What was seen (2026-12-02, M1 iMac, natively):**

| | system power (PSTR) | plug |
| --- | --- | --- |
| awake, idle desktop, 140 nits | 19.56 W | 23 W |
| awake, backlight off (`dpms off`) | 12.80 W | 14 W |
| asleep 5 minutes (`systemsleep -t 300`, 59 readings) | 12.43 W (12.42 to 12.45) | 14 W |
| awake again, 140 nits | 19.77 W | 23 W |
| asleep 10 minutes (the minimum image, started from memory) | 11.94 W (11.86 W after the first of 120 readings) | 14 W |

(The full image of the final tree, with `apple_dcp` on and the lab's USB
stick in; an earlier run of 2 minutes: 19.56, 12.77, 12.69, 19.74 W.)

- Going to sleep takes 0.4 to 0.5 s (0.3 s of it the wait for the syslog
  to be written), waking 50 ms through power_daemon (Ethernet's interface
  already down), 270 ms with `-k`; the backlight is on again right after,
  Wi-Fi joins again within about 2 s, `mcp_server` answers.
- **The interrupt wakes the Mac.** `-K 5000 -f 0x800` (no looks by the
  clock, so only an interrupt can wake the CPU after the command): "the
  test command was answered 183 us after it was sent", "the CPU waited for
  the answer; the sleep ended 188 us after it" natively, 186 us as a guest.
  The button's notification takes the same way (the same mailbox, the
  same handler).
- 10 sleeps of 30 s in a row through power_daemon: all woke on time
  (30.001 to 30.003 s), the network came back each time.
- What wakes the boot CPU in the sleep (the log's `device interrupts in
  the sleep`): over 5 minutes 6834 times, 6792 of them the USB controller
  of the back-left port (vector 889), 59 the SMC's mailbox (the power
  readings), 5 the SSD. That controller stays running because of the
  lab's USB stick: the disk device manager keeps every disk open, and
  `usb_disk` then keeps its bus out of U3 (as on x86), with the keyboard,
  mice and receiver behind the same hub. The other controller (the
  tether's port) is suspended. In a 5 s sleep the CPU woke only 3 times,
  so the controller's interrupts come in bursts. What they cost was not
  measured.
- As a guest of the hypervisor it all works too (the serial console shows
  the steps), with more wake-ups.

What sleep saves over the backlight off is small (0.4 W): the CPUs were idle
anyway, and the panel, the display pipe and the coprocessors stay
powered.

**Linux goes much deeper.** Fedora's `systemctl suspend` (s2idle, the
only state it offers here) on the same Mac, 2026-12-02: the plug fell from
23 W to **0.0 W** (below its resolution) within 5 s and stayed there for
two minutes. Its journal (`run/linux-s2idle-journal.txt`) ends with the
display coprocessor powering its pipe off (`power_down_M3`,
`VideoInterfaceIOAV::did_power_off: setPower(0)`, "display HPD removed",
`set_device_enabled_gated: requested state: 0`, `dcp_poweroff() done`)
and `PM: suspend entry (s2idle)`. Linux cannot be woken remotely either
(its `macsmc-rtc` has no alarm): a power cycle ended it, the Mac came back
in Fedora 37 s later, and the SSD's 14 reference ranges hashed as before
(`run/nvme/sentinels-after-s2idle.txt`). Whether it would have woken on
the button is not seen. So the SoC and the machine have a far deeper idle
than this sleep reaches. The next steps, in the order Linux takes them:
the display coprocessor's power off and on again (`apple_dcp`: the pipe
off, then on with the boot frame buffer as its layer again: nobody here
knows yet whether the picture comes back), the SSD's controller asleep
(`apple_nvme` has no suspend yet; Linux puts ANS to RTKit's sleep), the
power domains of idle devices off (PMGR), the Wi-Fi and Bluetooth
functions in D3. Each of them can be measured with `sleep_statistics`.

**Deeper sleep, step by step (2026-12-03, full image of `apple-hwtest`,
natively, the lab's stick in).** System power (PSTR) through the SMC, 20
readings awake, 11 in each 60 s sleep (`state/s2idle/sleep-steps.sh`);
the plug's own readings come in whole watts. Linux on the same Mac the
same day (`state/s2idle/linux-steps.sh`, Fedora 7.2.12, its `pm_test`
levels, which suspend and wake by themselves):

| | air/OS | Linux |
| --- | --- | --- |
| awake, idle desktop, 140 nits | 19.61 W (plug 23 W) | 19.62 W (plug 23 W) |
| awake, backlight off | 12.81 W (plug 14 W) | 12.27 W (`brightness` 0, plug 14 W) |
| awake, display pipe off | | 4.50 W (DPMS off through kwin: `dcp_poweroff()`, plug 5 W) |
| A: asleep as before | 12.45 W | |
| B: A + the SSD's controller asleep | 12.48 W | |
| C: B + its power domains off (ans2, apcie_st) | 12.41 W | |
| D: C + idle SoC domains off | 12.30 W | |
| E: D + display pipe off | **4.41 W** (plug 5 W) | |
| F: E without the SSD's steps | 4.43 W | |
| G: F + the USB bus with the stick in U3 | **2.95 W** | |
| final image, defaults (USB in U3, idle SoC domains off) | **10.88 W** (plug 12 W) | |
| final image, + `apple_dcp` `sleep_power_off true` | **2.93 W** (plug 3 W) | |
| Linux `pm_test devices` (every driver suspended) | | plug 0 to 3 W; did not come back by itself (below) |
| awake again after each sleep | 19.76 to 19.79 W | |

- **25 sleeps in a row** (`state/s2idle/sleep-cycles.sh 25 30`, all of
  it on: the pipe off, the SSD's controller asleep with its domains off,
  the idle SoC domains off): every one woke on time (29.999 to 30.000 s),
  4.398 to 4.407 W asleep, going to sleep in 0.65 to 0.79 s, awake in
  0.33 to 0.35 s; the pipe came back each time with the layer registers
  at 0x13f4000, the SSD's controller each time (60 to 85 ms), Wi-Fi in
  24 of 25 (below). Before each sleep a 32 MiB file was written and synced, during
  each a second one (its writes waited for the controller); the 50
  checksums matched in the cache, and again read from the disk after a
  restart; the SSD's 20 reference ranges outside the air/OS partition
  hashed as before (`run/sleep2/`). The display coprocessor's own log of
  the power off and on (`run/sleep2/dcp-power-cycle-firmware-log.txt`)
  is Linux's of 2026-12-02 message for message: `power_down_M3`,
  `setPower( 0 )`, "display HPD removed", then `set_device_enabled_gated:
  current state: 0, requested state: 1`, `setPower( 1 )`, the mode
  (`8000000b`, as for Linux), "display HPD asserted", the M3 firmware
  loaded, "switch to normal mode succeeded".
- **The display pipe is the sleep.** Powering it off as Linux does for
  DPMS off (`apple_dcp`, `sleep_power_off true`) takes 7.9 W, everything
  else together 0.15 W. The sequence (13.5 firmware, as Linux'
  `iomfb_poweroff()`): a swap that clears every layer with the backlight
  off, A467 `abort_swaps_dcp`, A457 `last_client_close`, A472
  `setPowerState(0)`: 170 ms. Back on: A410 `set_display_device(0)` (it
  answers 2), A472 `setPowerState(1)` (answered after 3 ms), A412 the
  mode (answers 2 at once: the mode is still set), and a swap with the
  boot frame buffer as layer 0 (format `w30r`, 4480x2520, stride 17920,
  device address 0x13f4000 on the display DART, which the layer register
  and the device tree's `iommu-addresses` both give): 206 ms. The
  firmware asks for the backlight again (D593) and gets it.
- **What says the picture is back** (nobody has looked at the panel): the
  pipe's layer registers read 0x13f4000 (the boot frame buffer) before
  the power off and again after the power on; the swap with the layer is
  accepted and completes; awake again the Mac draws 19.77 W at 140 nits,
  what it drew before (with the pipe still off it would draw less, with
  the backlight off 7 W less); brightness requests work after the wake
  (`screenmode -b 1`: 41.2 W, plug 47 W; back to 0.519: 19.69 W). What
  the owner has to see: `apple_dcp` settings `sleep_power_off true`, a
  sleep, then the desktop as it was, its colours too (`w30r` is m1n1's
  format; `sleep_layer_format l10r` would be Linux' for its 10 bit
  frame buffers). If the picture stays black, the backlight still
  answers: restart.
- **The SSD's controller asleep saves nothing measurable** (12.48 against
  12.45 W; with its two power domains off 0.04 W less), as ANS idles by
  itself. It works (the controller shut down as for a restart, RTKit's
  sleep, the domain's reset; back as at boot: firmware, controller, I/O
  queue, in 60 to 85 ms; writes meanwhile wait), but stays off by default:
  not worth a risk to a disk that also holds macOS.
- **The power domains on in the sleep** are in the syslog (`apple_smc:
  power domains on in the sleep`): 49 without the always-on ones, 43 with
  the idle ones off. Linux, awake, has 58 domains on, always-on ones
  included; air/OS has on besides what Linux has: every UART (only uart0
  and uart2 have enabled nodes) and their parent uart_n, every SPI block
  (spi1 is the NVRAM flash's, spi0 and spi3 belong to disabled nodes,
  spi2 and spi4 to none), i2c2 and i2c4 (disabled nodes), mca1,
  pms_sram, and the four that now go off
  for the sleep (`dispext_cpu0`, `dispext_fe`, `ane_sys`,
  `pmgr_soc_ocla`: 0.11 W). The list is `sleep_power_off <label> ...` in
  the settings file `apple_smc` (children before parents; "none" for
  none).
- **20 more sleeps with the USB bus in U3** (`sleep-cycles.sh 20 30`, the
  pipe off too, the SSD's controller left running): all woke on time at
  2.93 to 2.95 W; after each the same 9 USB devices, the stick's first 16
  MiB hashed the same, the pipe and its layer registers back, Wi-Fi and
  DHCP back; 40 files written around the sleeps read back from the disk
  after a restart; the reference ranges unchanged.
- **Wi-Fi did not always come back** in the first series (not in the
  second): of its 33 wakes (the steps, the 25 sleeps, two `systemsleep
  -u`), once it stayed in AUTH until the next sleep 14 s later (joined
  after that one), and once (after the second `systemsleep -u`) it
  joined and sent DHCP requests that got no answer for 7 minutes (one
  "Ignoring DHCP_ACK not for us" right after the join): the Mac was
  awake (23 W) but unreachable, and a plug cycle brought it back. The 10
  sleeps of 2026-12-02 and the 21 wakes of the second series were clean.
  airos-works/haiku#285: "Wi-Fi after a sleep" below.

- **USB with a disk in U3** (step G, 1.45 W). A disk on a bus kept the
  bus running in a sleep (x86's rule: a card reader may come back as
  another device and its volumes with it), here the back-left one with
  the Genesys hub, the keyboard's own hub, keyboard, mouse, the AV
  adapter, the stick and a card reader. `xhci`'s setting
  `idle_suspend_disks` suspends such a bus too; it is on by default for
  Apple Silicon's ports only (`xhci_fdt`), off elsewhere, and
  `idle_suspend_disks false` in the `xhci` settings brings the old way
  back. After every sleep the same 9 devices were there and the stick
  read back the same 16 MiB (raw) (cycles below). Not tried: a card in
  the reader, mounted, across a sleep; a keyboard typing afterwards
  (nobody at the Mac; its driver and devices are back).
- **What the rest costs, by Linux** (`state/s2idle/linux-parts.sh`:
  Fedora awake with the display pipe off through kwin, 30 readings each,
  one part after the other): display off 4.69 W; Ethernet unbound
  (`tg3`) 4.57 W; its root port in D3hot 4.53 W; Bluetooth blocked
  (rfkill) 4.54 W; **USB autosuspended everywhere 3.24 W**; Wi-Fi blocked
  (rfkill) 2.98 W; all back 4.55 W. So USB is the next 1.3 W: in air/OS's
  sleep the back-left controller keeps running for the lab's stick and
  card reader (a disk on a bus keeps it running, as on x86), with the
  hub, the keyboard's hub, keyboard, mouse and adapter behind it. Wi-Fi
  is down in the sleep already (`bwfm_stop`: "mpc" on, the radio off
  while not joined); Bluetooth costs nothing measurable.
- **Linux suspends, but it does not come back by itself.** `pm_test
  devices` (every driver's suspend, then a 60 s wait and the resume) took
  the plug to 0 to 3 W and stayed there: no network, no wake after 10
  minutes; a plug cycle brought the Mac back in Fedora (its journal ends at
  `PM: suspend entry (s2idle)`). So the 0 W of 2026-12-02 may have been the
  same hang rather than a sleep that could have been woken. `pm_test freezer`
  came back. No more Linux suspends were tried.

### Wi-Fi after a sleep (airos-works/haiku#285)

The network goes down for the sleep in the kernel (the compatibility
layer's power hook takes the interface down: `bwfm_stop`, the firmware
leaves the network) and up after it (`bwfm_init`, a scan, the firmware's
join, net80211's handshake, then DHCP in INIT-REBOOT). What could leave
it hanging, and what now catches it:

- **A join that never ends.** The firmware joins by itself and reports a
  failed join as `BWFM_E_SET_SSID`, which the driver did not ask for;
  net80211's management timer, which gives up a join without an answer,
  is not armed for the firmware's join. Nothing ever left AUTH. Now the
  driver asks for the event (a failed one: "join failed in AUTH ...,
  scanning again") and gives up a join that is not done 10 s after it
  started, the handshake included ("join of ... not done after 10 s, in
  AUTH ...: scanning again").
- **Joined, no traffic.** What the 7 minutes looked like is what a join
  whose pairwise key never reached the firmware does (made on purpose,
  below): link up, DHCP requests out, no answer. Nothing restarted
  anything. Now net_server (`AutoconfigLooper`) restarts a wireless
  interface that is up, auto-configured and has a link but no lease 30 s
  after the link came, or no link 60 s after it went ("no DHCP lease 32 s
  after the link came: restarting the interface (restart 1)"): down and
  up, so the firmware resets and joins again. Each restart without a
  lease in between doubles the wait (up to 16 times); from the second one
  net_server may also join a saved network again. An interface taken
  down, configured by hand or told to leave its network is left alone.
  This is not Apple-specific: every Wi-Fi driver gets it.
- **Transmits blocked for good** (a flowring that never opens, a queue
  restart that never comes) would look the same; `bwfm_start` now asks
  the bus again instead of waiting for a restart, and the PCIe bus logs
  a block of more than 5 s ("no transmits for N s: ..." with the
  flowrings' states and the packet IDs in use).
- The driver logs authentication, association, deauthentication and
  link-loss events after a join with status and reason.

Neither failure came back in the series below, so which of the two
causes it was is not known; the recovery was seen for both on purpose.
The lab switches (`~/config/settings/kernel/drivers/broadcomfmac`, the
first n occasions since the driver was loaded):

	test_stall_join 1          # the firmware is not asked to join
	test_drop_pairwise_key 1   # the handshake's pairwise key never reaches it

Seen on 2026-12-03 (natively, the image of apple-hwtest after the fix),
one 20 s sleep each: `test_stall_join 1`: the join timed out after 10 s,
the next one worked, the gateway answered 15 s after the wake;
`test_stall_join 8`: eight joins timed out one after the other,
net_server restarted the interface 68 s after the wake (its "no link"
wait), the ninth join worked, 100 s; `test_drop_pairwise_key 1`: joined,
DHCP got no answer, net_server restarted the interface after 32 s, the
lease came 3 s later (39 s after the wake). Leaving the network on
purpose (`ifconfig ... leave`) for 150 s: no restart.

The series: `state/wifi285/wifi-cycles.sh <cycles> "<seconds> ..." <tag>`
on the Mac (sleeps of the given lengths in turn, through power_daemon;
after each the time to the association and to the gateway's first
answer, whether DHCP finished, 20 pings of 1400 bytes; the cycle's Wi-Fi
events in `wifi-<tag>-events.txt`; a cycle without an answer in 120 s
gets its diagnostics in `wifi-<tag>-fail-N.txt`). Results in
`run/wifi285/`:

- before the fix (the image of e9f04cee30, sleeps of 30 s, the display
  pipe left on): 28 of 28 clean, the gateway answered 3 s after each wake.
- after it (the image of apple-hwtest, the display pipe off and the
  SSD's controller asleep in each sleep, as in the first series): 110 of
  110 clean, sleeps of 30, 60, 120 and 300 s in turn (77, 11, 11 and 11
  of them, 2.1 hours asleep): the gateway answered 3 s after the wake
  (twice 4 s), DHCP renewed the lease every time, 20 of 20 pings of 1400
  bytes each time, no join failed or timed out, net_server restarted
  nothing. (A first try of the series stopped after 10 cycles: the
  system time goes on in a sleep, and net_server counted a sleep of 60 s
  or more as a lost link and restarted the interface at the wake; fixed
  before the 110.) Seen meanwhile, not Wi-Fi: from a 120 s sleep on, the
  USB bus with the lab's stick logged transfer timeouts after most
  wakes (`hub 12: error updating port status`, `max transfers count
  exceeded`, `usb_disk: acquire_sem failed`), and from the 37th cycle
  going to sleep took 9.5 to 13.6 s instead of 0.7 s (airos-works/haiku#286).

### USB after a sleep (airos-works/haiku#286)

In the 110 sleeps of #285 the back-left bus (the Genesys hub, the
keyboard's hub, keyboard, mouse, the 2.4 GHz receiver, the AV adapter's
Billboard device and the lab's stick, all at high speed or slower: the
port runs USB 2 until the port controller reports a new plug) logged
transfer timeouts after most wakes, and from the 37th sleep on going to
sleep took 9.5 to 13.6 s instead of 0.7 s. The logs (`run/wifi285/
long-syslog*.txt`) show the order:

- At each wake, before `xhci` resumed, "control pipe 13: timeout waiting
  for queued request to complete" (pipe 13 is the hub's: its port status,
  asked every second) and `usb_disk: acquire_sem failed ... timed out`.
  Requests queued while the bus was suspended wait for the sleep's end,
  and the system time goes on in a sleep: their 5 s and 10 s timeouts
  were over at the wake. 30 s sleeps did it too, every other one.
- The waiters then cancelled their transfers while the controller was
  still halted. `StopEndpoint()` found the endpoint stopped (by the
  suspend) and succeeded, the ring was cleared and its descriptors freed,
  and Set TR Dequeue was refused without a word ("controller halted"):
  the controller's dequeue pointer stayed on the freed TRBs. The next
  request after the resume never completed ("TRB ... was not found in
  the endpoint" 5 s later, when its cancel reset the ring properly).
- Each time the controller went on in memory the endpoint had given to
  other transfers meanwhile. From the 37th sleep the cancels' Stop
  Endpoint commands timed out (one raced the halt), every resume logged
  "HCH start up timeout", the hub's ring filled ("max transfers count
  exceeded"), `usb_disk` timed out every 10 s, and each suspend sent one
  Stop Endpoint after another to a controller that no longer answered:
  800 ms each, the 9.5 s.

Fixed in `apple-hwtest` c25db3b82a:

- `device_manager_suspended_time()` counts the time the devices spent
  suspended (from the end of `device_manager_suspend()` to the start of
  `device_manager_resume()`), and `device_manager_acquire_sem_awake()` is
  a wait whose timeout leaves it out. `ControlPipe::SendRequest()` and
  `usb_disk`'s transfers use it: a request queued in a sleep completes
  after it. A wait inside a suspend hook still times out as before.
- A cancel while the bus is suspended to idle cancels the transfers but
  leaves their descriptors on the ring and the endpoint closed to new ones
  (`cancel_deferred`); the resume clears the ring once the controller
  takes commands again ("ring cleared after the cancel in the sleep").
  `fIdleLock` keeps cancels out of the suspend and the resume themselves.
- A suspend stops sending Stop Endpoint after the first one timed out;
  a failed Set TR Dequeue and the controller's status at an HCH timeout
  are logged.

The series (`state/usb286/usb-cycles.sh <cycles> "<seconds> ..." <tag>
stress` on the Mac: sleeps of the given lengths in turn through
power_daemon; with "stress" a reader of 64 MiB of the stick's raw device
is started right before each sleep, so that its transfers are under way
while the bus is suspended; after each wake the USB lines of the syslog,
`listusb` and a hash of the stick's first 16 MiB; results in
`run/usb286/`):

- before the fix: the 110 sleeps of #285 above (no reader: the hub's
  own requests did it), timeouts after most wakes from the first 120 s
  sleep, 9.5 to 13.6 s to go to sleep from the 37th.
- after it (2026-12-03, the image of `apple-hwtest`, natively, the
  display pipe off in each sleep, the keyboard's wake armed, below): 44
  sleeps of 120, 300, 150 and 180 s in turn (11 each, 2.2 hours asleep),
  the reader under way at every suspend: no USB error line at all in the
  syslog (no timeout, no "not found", no cancel in a sleep was needed:
  the readers' transfers simply finished after the wakes), going to sleep
  in 566 to 625 ms, waking in 294 to 330 ms, the same 9 USB devices and
  the same hash of the stick's first 16 MiB after each wake, 3.02 to 3.13
  W asleep (3.04 W on average, with the stick's reads). 43 of the 44 woke
  by the timeout; cycle 38 ended 38 s into a 300 s sleep "by USB device
  (remote wake-up)": the controller's interrupt (vector 889, once) woke
  the CPU, the root port was in Resume (portsc 0x400fe3). Nobody is known
  to have been at the Mac (21:24 local time); which device sent it is not
  known (the keyboard, or the 2.4 GHz receiver, whose own keyboard and
  mouse are nearby). See "A USB keyboard wakes the Mac".

### A USB keyboard wakes the Mac

The way of "Not seen" 3 (a) below, remote wake-up (`apple-hwtest`
92ec4069ee):

- `usb_hid` asks for each device with a keyboard handler to be a wake
  source (`usb_ioctl(B_USB_WAKE_SOURCE)`). Where the controller can be
  woken by its devices (`xhci` with `idle_wake`, on by default for Apple
  Silicon's ports since `xhci_fdt` says so, off elsewhere), the bus
  manager switches remote wake-up on (SET_FEATURE DEVICE_REMOTE_WAKEUP)
  for the device and for every hub between it and the controller, where
  their configuration offers it, and reads the device status back. It
  stays on while the Mac is awake, where it does nothing. The syslog:
  `usb: wake source 1/0/2/1: remote wake-up on for 05ac:0220: done (device
  status 0x2)`, then the same for the keyboard's hub 05ac:1006 (0x2) and
  the Genesys hub 05e3:0608 (0x3: self-powered and remote wake-up). The
  2.4 GHz receiver (25a7:fa61) has a keyboard too and is armed the same
  way; the Logitech mouse is not.
- In a sleep the root port with a wake source behind it goes to U3 as
  before, but the controller is not halted: its endpoints are stopped,
  its doorbells held back and commands refused, the events of the
  suspend itself taken, and then it only reports what a port does. A
  keyboard's remote wake-up comes up through its hubs as resume
  signalling, the root port goes to Resume (link state 15), and the
  port status change event interrupts the boot CPU (the controller's
  vector, 889 for the back-left port). No thread runs in a sleep, so
  `xhci`'s interrupt handler reports the wake event itself
  (`device_manager_wakeup_event()`): "USB device (remote wake-up)" when
  an armed port is in Resume, "USB port change" for a device that came
  or went. The resume drives the port from Resume to U0 after 20 ms, as
  for a resume of its own.
- `idle_wake false` in `~/config/settings/kernel/drivers/xhci` halts the
  controller in a sleep, as before; `test_idle_wake true` has the
  controller send an event every 2 s in a sleep (MFINDEX wrap events),
  which ends it as a key press would (needs a restart, as all `xhci`
  settings; not tried on the Mac: the hub test below did more).

Nobody can press a key in the lab, but the keyboard's hub can make the
same signal: it switches its ports' power one by one (wHubCharacteristics
0x8d), and a hub with remote wake-up on that is suspended with a port
change pending wakes its host at once. `usbhubport` (`src/tests/kits/device/usbhubport`,
a test tool through `usb_raw`: `jam -q usbhubport`, copied to the Mac)
switches the mouse's port off and on right before a sleep; the mouse
connects 5 ms after the power, and the change waits for the stack's next
look at the hub, up to a second later (`state/usb286/wake-pending.sh`):

- 2026-12-03, natively: of 5 such sleeps through power_daemon, 4 ended
  at once, "woken by USB device (remote wake-up)" (going to sleep 413 to
  423 ms, awake again 62 ms later): the root port in Resume when the
  interrupt came (`the sleep was ended by port 0: portsc 0x400fe3, usbsts
  0x18`), driven to U0 by the resume, the mouse enumerated afterwards. In
  the fifth, and in one through the kernel only (`systemsleep -k`), the
  stack had taken the change before the suspend ("new device connected"
  before "wakes the system"): nothing was pending, and the sleep lasted
  its 60 s. (The hub then also logs "new device on a port that is already
  in use" and a halted endpoint of the old mouse: switching the power off
  sets no change bit, so the stack never saw the mouse go. That is the
  test's doing.)
- A wake in the middle of a sleep, with the CPU in deep WFI: cycle 38 of
  the series above (38 s in, the controller's interrupt once); and in the
  #285 sleeps with the bus kept running, vector 889 woke the CPU 6792
  times in 5 minutes.
- What it costs: nothing measurable. The same boot of the image, two
  sleeps of 60 s each way, SMC PSTR: with the display pipe on 10.80 W
  armed (10.797, 10.802) against 10.79 W with `idle_wake false`
  (10.791, 10.788); with the pipe off 2.92 W both ways (2.922, 2.917
  against 2.911, 2.924). The controller in a sleep raises no interrupt
  unless a port does something (`device interrupts in the sleep`: only the
  SMC's 435).
- After every wake, armed or not, the Apple keyboard sends one report
  (8 bytes, `usb_hid: 05ac:0220 endpoint 0x81: first report since the
  wake`, logged since), whatever ended the sleep.

Spurious wakes, the keyboard and everything else on the bus left alone:
in the 44 sleeps of the #286 series (2.2 hours asleep, wake armed
throughout) one ended early, cycle 38, by a remote wake-up from a device
nobody knowingly touched; then `usb-cycles.sh 14 "300 600" idle`
(2026-12-03, 11:03 to 12:51 UTC, the display pipe left on, no reader):
14 of 14 woke by the timeout, 1.75 hours asleep, no USB error, the same 9
devices, and the controller's vector never once in `device interrupts in
the sleep`. So 57 of 58 sleeps, 3.9 hours, without a wake nobody asked
for; the one is not explained. Candidates: the 2.4 GHz receiver (armed
for its keyboard; its wireless mouse and keyboard are near the Mac and
may send something), or someone at the Mac. If it comes back, the
`usb_hid ... first report since the wake` lines show which devices
reported right after it, and `idle_wake false` switches the feature off.

What only someone at the Mac can show (the owner's test):

1. Start air/OS from the SSD with this image; `grep "wake source"
   /var/log/syslog` lists the keyboard 05ac:0220 with device status 0x2.
2. `sleep_on_request true` in `~/config/settings/system/power`, then
   "Sleep" in the Deskbar's Shutdown menu (or `systemsleep -t 600` in a
   Terminal), and wait until the screen is dark (5 s).
3. Press a key (Shift will do) on the Apple keyboard. The picture comes
   back within about a second; `systemsleep` prints "woken by USB device
   (remote wake-up)"; the syslog has `usb xhci 1: the sleep was ended by
   port 0: portsc 0x...fe3` and `port 0 was woken by its device`, and the
   keyboard types afterwards.
4. The same with a key on the keyboard of the 2.4 GHz receiver (if it
   wakes too, that is the receiver's remote wake-up). Moving or clicking
   the Logitech mouse should not wake the Mac.

### Not seen, and how

1. **The power button ending a sleep** (someone at the Mac): `sleep_on_request
   true`, "Sleep" in the Deskbar's Shutdown menu, the screen goes dark;
   a short press: the picture comes back, `apple_smc_button: the power
   button was pressed`, `s2idle: woke up (wake event: power button)`, and
   no "Shut down?" dialog for that press. Then it can be on by default.
2. **USB devices in U3** on these controllers: the lab's stick keeps the
   keyboard's bus running. Without a USB disk, the receiver, keyboard and
   mice should come back after the sleep (`listusb`, they type).
3. **A key press ending a sleep** (someone at the Mac): way (a) below is
   done ("A USB keyboard wakes the Mac", with the owner's test); the
   bus's part was shown with the keyboard's hub. What was written before:
   two ways, both for someone at the Mac: (a) remote
   wake-up: SET_FEATURE(DEVICE_REMOTE_WAKEUP) to the keyboard and its hub
   before the sleep, the controller left running (not halted) with its
   ports in U3, and a port status change event whose link state is
   "Resume" (15) reported by `xhci`'s interrupt handler as a wake event:
   a halted DWC3 has no wake line this port knows of (no PME as on PCI);
   (b) the keyboard's bus left running (as the lab's stick already keeps
   the back-left one) and a completed interrupt transfer of a HID
   keyboard taken as a wake event, in the interrupt handler, since no
   thread runs in a sleep. (b) needs to know first what the 12 interrupts
   a minute of that controller in a sleep are (`device interrupts in the
   sleep`, vector 889): a receiver that reports by itself would wake the
   Mac at once.
4. **Hours asleep.** The longest sleep was 10 minutes.
5. **The picture after the display pipe's power on** (someone at the
   Mac): `sleep_power_off true` in `~/config/settings/kernel/drivers/
   apple_dcp`, `systemsleep -t 20`; the desktop has to come back as it
   was, colours too. If it does, the setting can be on by default.
6. **Ethernet in D3.** Linux saves 0.13 W by unbinding `tg3` and 0.04 W
   more with the root port in D3hot (below); air/OS only takes the
   interface down (`bge_stop`), the function stays in D0.

## The GPU

`src/add-ons/kernel/drivers/graphics/apple_agx` drives the M1's GPU (AGX
G13G): milestones 0 to 3 of `state/agx-gpu-plan.md`. It serves Linux'
asahi UAPI to Mesa's asahi driver, which renders OpenGL ES off screen on
the GPU with the same pixels as Fedora's on this Mac ("Mesa on the GPU",
below), and in windows: GLTeapot, GLInfo and other BGLView applications
on the desktop ("On screen", below; milestone 4), straight into the
screen, Summit composited on the GPU ("Into the screen, and Summit",
below; milestone 5). The GPU's Mesa is an EGL vendor in the full image
that is used only where the device answers, built by airos-ci from
airos-works/mesa branch `airos-25.3.6-asahi` ("Shipping", below;
milestone 6). Vulkan 1.4 runs on it too: Mesa's asahi Vulkan driver
(honeykrisp) with Khronos' loader, windows through Mesa's Wayland WSI and
Haiku's in-process Wayland server, from the same branch and build
("Vulkan", below); `tools/apple-silicon/mesa/build.sh` still makes a trial
directory a program is started with, for a Mesa under work. The kernel test of milestone 2
(`agx_tool replay`, a render Mesa built on Linux) is still there. The
design, the routes and what was found are in the plan; the not obvious
things in BOOT.md ("The GPU").

The OS never drives the GPU: a coprocessor (the "gfx ASC") runs Apple's
RTKit firmware, which macOS 13.5 installed and Apple's boot loader loaded.
The driver shares memory with it through the GPU's MMU (the UAT, 16 KiB
pages, three levels) and rings doorbells through its mailbox:

1. the "gfx" power domain, the ID registers, m1n1's init data blobs from
   reserved memory, compared with the driver's own (the probe; nothing is
   written);
2. the coprocessor's CPU started; the handoff page: our magic in, the
   firmware's back; TTB slot 0: a lower half of our own, the boot loader's
   kernel half;
3. the init data (a tree of some 70 structures: HwDataA, HwDataB, Globals,
   the channels' rings, statistics) in the kernel half, from 0xffffffa000000000,
   and the ten register ranges the firmware wants mapped for it, at the
   addresses Linux uses;
4. "Initialize" on the device control ring, RTKit started
   (`BootStarted()`, interrupt-driven), endpoints 0x20 and 0x21, the init
   message with the init data's address, the device control doorbell, a
   kick;
5. the firmware takes "Initialize" off the ring: it accepted the init
   data. Then a cache flush (the Rust driver's `DestroyContext` of no
   context) and m1n1's idle time stamp update, each waited for.
6. a render (`agx_render.cpp`, after the Rust driver's `queue/render.rs`,
   `workqueue.rs`, `buffer.rs`, `event.rs`, `mmu.rs`): a user VM (a lower
   half of its own, bound to a TTB slot 1 to 63, the slot's ASID
   invalidated by a `tlbi aside1os`), its buffers mapped where the
   capture had them; event slots with their stamps; a render queue (a
   notifier, a GPU context, a tiler heap of 128 KiB blocks in the VM's
   driver range with its descriptor in a buffer manager slot, a vertex
   and a fragment work queue); per render a scene, the fragment command
   behind a barrier on the vertex queue's stamp, the tiler heap's
   descriptor (once) and the vertex command, each with its micro sequence
   (start, wait for idle, finalize, retire the stamp); the rings
   announced on pipe 2 of their type and rung; done when both stamps
   reach their values. Freed objects of the heaps the firmware caches
   wait for a firmware cache flush before they are used again.

Afterwards the driver's thread reads the firmware's channels (log,
statistics, events, ktrace) on every mailbox interrupt and ten times a
second. The firmware switches the GPU on and off by itself; a "kick"
doorbell wakes it.

It refuses any firmware but 13.5.0 (`apple,firmware-compat`; checked
before anything else, with the device tree's other properties the driver
needs: on anything else it logs "not used: ..." and publishes no device),
any GPU but a G13G with one cluster (the ID registers, read once its power
domain is on: "not used: not a G13G ..."; the device then answers no
request), and a second start in one boot (a driver loaded
again: a firmware cannot be started twice). It never touches the frame
buffer or the display coprocessor. A crashed firmware stays crashed until
the Mac restarts: the GPU is then lost, new programs draw with softpipe
and those that were drawing go on without it; a GPU fault or timeout
loses only the queue that caused it ("Failures while programs draw",
below).

On by default since milestone 6; `/boot/home/config/settings/kernel/drivers/apple_agx`
switches it off and holds the lab's options:

	enable false           # off: no firmware start, no device (Mesa's asahi vendor steps aside)
	start false            # only the probe: the firmware is not contacted
	trace true             # every RTKit message, every GPU on/off, the I/O mappings
	idle_timestamp false   # leave out m1n1's idle time stamp update
	crash_test true        # only in a build with APPLE_LAB_AGX_CRASH_TEST = 1
	lab_faults true        # agx_tool inject and fragment allowed ("Failures while programs draw")
	fault_control 0        # hard GPU faults (default 0xb: soft faults, as Linux and macOS)
	inject_timeout_after <n>   # a GPU timeout in the n-th submission of the boot
	inject_crash_after <n>     # a firmware crash in the n-th submission
	watchdog <s>           # no job finished in <s> s with jobs in flight: the GPU is lost (30; 0: never);
	                       # at a third of it the stall is described and what can be is undone
	bo_run_kib <k>         # the largest run of a buffer's memory (2048; 16: all in 16 KiB runs)

`/dev/graphics/apple_agx/0` reads as a report. `agx_tool` (the lab
image's `~/config/non-packaged/bin`):

	agx_tool                    # the report
	agx_tool blobs <dir>        # m1n1's and the driver's blobs, for the host test
	agx_tool kick [<n> [<ms>]]  # ring the kick doorbell
	agx_tool dc flush|idle_ts   # one device control command, timed
	agx_tool alloc <MiB> <s>    # the 16 KiB allocation stress test
	agx_tool replay <capture> [<runs>] [fault] [dry] [dump <f>] [ppm <f>]
	agx_tool alloc <MiB> <s> runs   # the same with buffer memory (16 KiB aligned runs)
	agx_tool inject timeout|crash|none [<team> [<after jobs>]]   # a failure in a coming submission
	agx_tool fragment <MiB>|0   # free memory cut into runs of 16 KiB at most, held; 0 gives it back
	                            # the kernel test: one render of a capture

### The bring-up loop

Every firmware start as a guest of m1n1's hypervisor first (a crashed
firmware needs a restart, which the hypervisor makes hands-free). The
driver can come from the boot archive, so that a new build needs no new
image on the stick:

	# build-hw/UserBuildConfig (before the include):
	APPLE_LAB_AGX = 1 ;            # the settings and agx_tool in the image
	APPLE_BOOT_ARCHIVE_AGX = 1 ;   # the driver and its settings in the archive
	APPLE_LAB_AGX_SETTINGS = /mnt/HaikuWork/m1imac/state/agx/apple_agx.settings ;

	jam -q -j20 airos-apple-boot-archive
	LAB_BUILD=/mnt/HaikuWork/m1imac/build-hw tools/lab.sh run
	tools/lab.sh log 'apple_agx|apple rtkit: apple_agx'
	tools/lab.sh ash '/boot/home/config/non-packaged/bin/agx_tool'

The image on the stick needs writing only when the tool changes or the
image's own copy of the driver should be the one (`lab.sh stick
build-hw/airos-apple-minimum.image`). `run/agx/` has the loop's scripts:
`waitlog.sh` (waits for a new run's log line), `boots.sh <n> <file>`
(n starts, one line each), `sentinels.sh` (the SSD's reference ranges, after
every power cycle).

**The kernel test (milestone 2).** A GL program's submission on Fedora is
the reference: `tools/apple-silicon/agx-capture` has `agxtri.c` (a
64x64 GLES2 triangle, EGL without a window, the pixels' FNV-1a printed)
and `agxcap.c` (an `LD_PRELOAD` that writes each asahi UAPI submission
with every bound buffer before and after the job, `agx_capture.h`).
Built and run in Fedora (`/tmp` is cleared at its restart):

	scp agxcap.c agxtri.c headers/private/graphics/apple_agx/agx_capture.h m1fed:/tmp/agxcap-src/
	cd /tmp/agxcap-src && gcc -O2 -shared -fPIC -o agxcap.so agxcap.c -ldl \
		&& gcc -O2 -o agxtri agxtri.c /usr/lib64/libEGL.so.1 /usr/lib64/libGLESv2.so.2
	AGXCAP_DIR=/tmp/agxcap ASAHI_MESA_DEBUG=nosoft,nocompress LD_PRELOAD=./agxcap.so ./agxtri out.ppm

(`nosoft`: no reliance on soft faults; `nocompress`: a plain twiddled
render target.) `agxcap_dump.py` shows a capture. The lab's capture is
`run/agx/cap/submit-000.agxcap` (5 MB, not in git: Mesa's shaders and
command streams). On air/OS (`mcp-put.py` it and `agx_tool` to
`/boot/home`):

	agx_tool replay tri.agxcap 1000 [ppm out.ppm]   # 1000 renders, compared with Linux'
	agx_tool replay tri.agxcap 1 dry dump d.bin     # the firmware structures, nothing submitted
	agx_tool replay tri.agxcap 5 fault              # the first render reads unmapped memory

It maps the capture's buffers into a VM of its own, runs the render
command, hashes the render target after every run, takes everything down
and copies the buffers back; the tool compares them with Linux' "after"
bytes and detiles the render target into the order `glReadPixels()` has.
Pass: `equal to Linux' (0 bytes differ)`, `FNV-1a d1d71333 in
glReadPixels() order`, `0 with another hash than the first`, the same
object count before and after.

**The tracer over Linux and over air/OS.** `tools/pi/trace_agx_light.py`
(`lab.sh sync` copies it) is m1n1's `hv/trace_agx.py` without the walk of
a whole user context at every TTB write and with the SoC watchdog hooked
(BOOT.md); it decodes the init data, every channel message and every work
item, and saves each work item's raw bytes as `gfxdumps/raw-*.bin` on the
Pi:

	tools/lab.sh bundle --var "chosen.asahi,efi-system-partition=cd3ca640-1ca5-4577-b9ac-4dbc4bab5bec"
	tools/lab.sh boot -m tools/trace_agx_light.py        # Fedora, about 3 min to ssh
	tools/lab.sh hv break; tools/lab.sh hv cmd 'agx_tracer.pause()'; tools/lab.sh hv cmd cont
	LAB_BUILD=/mnt/HaikuWork/m1imac/build-hw tools/lab.sh run -m tools/trace_agx_light.py   # air/OS

(Pause it while KDE's login screen renders, `resume()` before the program
to trace.) `run/agx/trace-initdata-diff.py` compares two traces' init
data, `run/agx/trace-wi-diff.py` their work items, and
`test/fwcompare.py <struct> <raw.bin> <dump> <name>` a work item of
Linux' with `agx_tool replay ... dump`'s field by field.

Host test, no Mac (`test/run.sh`): the structures against m1n1's model,
the soft float, the blobs from the Mac's real device tree and, with the
blobs `agx_tool blobs` saved on the Mac (`state/agx/blobs`), against
m1n1's field by field, the page tables walked by m1n1's own decoding:

	PYTHON=/mnt/HaikuWork/m1imac/venv/bin/python \
	src/add-ons/kernel/drivers/graphics/apple_agx/test/run.sh \
		state/ref/fedora-7.2.12.dtb m1n1/proxyclient state/agx/blobs

Pass, in the log (`trace true`):

	apple_agx: GPU ID registers: 0x4021100 0x40a04 0x30808 0x40404 0x1320300 0x101311, core masks 0xbf 0x0
	apple_agx: reserved memory: ttbs ...: 4 pages not the kernel's, 0 free ...
	apple_agx: blobs: HwDataA: first mismatch at 68, 11 bytes differ (equal with base P-state 1 ...); HwDataB: ... 4056 ...; Globals: match (74644 bytes)
	apple_agx: handoff: the firmware answered after 1006 us; TTB slot 0 set
	apple_agx: initialized: RTKit up in 436 us, "Initialize" taken 418 us after the init message, 2382 us from the start
	apple_agx: cache flush (DestroyContext, no context): No error, 60 us
	apple_agx: idle time stamp update: No error, 30 us
	apple_agx: GPU on, after ... ticks off
	apple_agx: GPU off, after 50321 ticks on

No "crashed", no "not started".

**What was seen (2026-12-02, M1 iMac, firmware 13.5.0):**

| | as a hypervisor guest | natively (from memory, `lab.sh native`) |
| --- | --- | --- |
| starts that reached "initialized" | 20 of 20 (`run/agx/boots-hv.txt`), each about 50 s from `lab.sh run` | 5 of 5 (`run/agx/natives.txt`; the report read through `mcp_server`), each about 65 s from `lab.sh native` |
| handoff answered | 1005 to 1006 us | 1004 us |
| RTKit up (hello to both power states "on") | 435 to 441 us | 427 us |
| "Initialize" taken after the init message | 417 to 423 us | 411 us |
| cache flush, idle time stamp update taken | 60 to 61 us, 30 to 31 us | 61 us, 30 us |
| the GPU on, then off again by itself | 50200 to 50331 ticks of 24 MHz (2.1 ms) after the init | the same |

- **Idle and kick.** After 10 minutes 25 s with nothing to do (the GPU off
  for 625 s by the firmware's statistics), the firmware was alive: three
  kicks woke the GPU three times (each on for 2.1 ms), a cache flush was
  taken in 280 us, the idle time stamp update in 21 us; no crash, no
  firmware log line. (The SMC's system power was 19.8 W with the GPU off;
  what the GPU saves when off was not measured.)
- **The 16 KiB memory scheme** (`agx_tool alloc 2048 600`: up to 2 GiB of
  contiguous, 16 KiB aligned runs of 16 KiB to 8 MiB, a third of them freed
  whenever 2 GiB are reached): as a guest 2632349 allocations in 10
  minutes (1.37 TB in all), none failed, every one aligned and contiguous;
  193 us mean (the kernel clears the pages), 2.45 ms at most, 7270
  (0.28 %) of 1 ms or more, all of them runs of several MiB. Natively for
  2 minutes: 548083 allocations, 192 us mean, 2.21 ms at most, 0.27 %
  over 1 ms.
- **A deliberate crash** (a build with `APPLE_LAB_AGX_CRASH_TEST = 1`,
  `crash_test true`: the init data's HwDataB pointer at unmapped memory):
  RTKit came up as always, and right after the init message and the
  doorbells the firmware asked for its crash buffer a second time: `apple
  rtkit: apple_agx: the firmware has crashed`, a crash report of nine
  entries ("Cver", "Ctim", "Crg8", "Ccst", "CasC", "Cmbx", "Crtk",
  "Ccdp", "Csta"); the device control ring was never taken. The driver
  logged "not started: the firmware crashed while taking the init data"
  and did nothing more. The rest of the system went on (Wi-Fi,
  mcp_server); `lab.sh run` restarted it through `shutdown -r` and the next
  start reached "initialized" 38 s after the command, hands-free.
- **The full image** of the same tree with default settings (no
  `apple_agx` file) on the SSD, started natively: the syslog says
  `apple_agx: off`, no device is published, the loader's 16 reserved
  ranges are out of RAM, and the desktop comes up as before; the SSD's 14
  reference ranges hash as before.
- What the probe found in the device tree and in m1n1's blobs, and the
  reserved memory that was free: BOOT.md ("The GPU").

**What was seen in milestone 2 (2026-12-03, M1 iMac, firmware 13.5.0,
Fedora 7.2.12-402 with Mesa 26.2.5 as the reference):**

- **Linux' start traced against air/OS'** (both as guests, the light
  tracer): the init data m1n1's model decodes (7,539 lines) is the same
  apart from addresses and the rings' physical pages; RTKit's messages
  are the same (air/OS sends the main CPU's "on" with the endpoint list's
  answer, Linux after the firmware's buffer request); the ID registers
  are read the same way. Linux follows the init with context
  invalidations, air/OS with the Rust driver's cache flush (the same
  command, no context). Nothing to fix (`run/agx/trace-*`).
- **The capture**: `agxtri` under `agxcap.so` on Fedora natively and as
  a traced guest: one submission (a fragment attachment command and a
  render command, 280 bytes), 16 buffers in 19 binds, one buffer written
  (the 64x64 render target, 16 KiB, twiddled); `glReadPixels()` FNV-1a
  d1d71333 in every run.
- **Dry run first** (`replay ... dry dump`): air/OS' structures against
  Linux' raw work items for the same render (`test/fwcompare.py`):
  RunVertex, RunFragment, both micro sequences (0x218 and 0x268 bytes),
  the barrier, the tiler heap's descriptor and init command, the scene,
  the notifier: equal except addresses, VM and buffer slots, event slots
  and stamp values, the queue's number, and `flush_stamps` (BOOT.md).
- **The first submission rendered** the triangle: the render target equal
  to Linux' (0 bytes differ, FNV-1a 4d5a8ed3), FNV-1a d1d71333 in
  `glReadPixels()` order, the PPM the same file as Fedora's; 649 us.

| | as a hypervisor guest | natively (`lab.sh native`, mcp_server) |
| --- | --- | --- |
| boots, 1,000 renders each (`run/agx/replays-*.txt`) | 3 of 3 (plus 1,000 + 1 in the first boot) | 3 of 3 |
| renders equal to Linux' | 4,001 of 4,001 | 3,000 of 3,000 |
| time per render (submit to both stamps) | 207 to 1,151 us, 239 us mean | 181 to 1,117 us, 251 us mean |
| stamps per 1,000 renders | 0 -> 0x3e800 and 0x1000000 -> 0x103e800 | the same |
| GPU objects before and after | 54 and 54 | 54 and 54 |

- **The fault test** (`replay ... 5 fault`): the first render's vertex
  stream at 0x3e00000000, where nothing is mapped. No fault event (the
  GPU reads zeros: soft faults, `fault_control` 0xb); 6 s later a
  timeout event for the vertex queue's slot; the fault register said
  "unmapped read at 0x3e00000000, VM slot 1, unit 0xa7"; the firmware's
  status "halted, halt count 1"; resumed, it finished that job's stamps
  and the next four renders were equal to Linux'. Objects 54 and 54. The
  first try, without the resume, left the firmware halted: no device
  control command was taken any more (a restart, hands-free).
- **Under the tracer** (`run -m tools/trace_agx_light.py`): two renders
  of air/OS, every work item decoded by m1n1's model, no parse failure;
  the decode equal to its decode of Linux' render apart from the values
  above.

### Mesa on the GPU (milestone 3)

**The interface.** `agx_uapi.cpp` serves Linux' asahi UAPI
(`headers/private/graphics/apple_agx/asahi_drm.h`, MIT, the header of
mainline Linux 6.16 and later; Mesa 25.3.6's copy is the same) and the
generic DRM requests Mesa's asahi driver uses (`drm.h`): the structures
unchanged, behind Haiku op codes (`apple_agx_haiku.h`; op code = the
Linux request's number, length = its structure's size: the Adreno
driver's scheme). Per open of `/dev/graphics/apple_agx/0`: buffer objects
(physically contiguous, 16 KiB aligned areas, cloned into the caller by
`MAP_BO` instead of `mmap()`), VMs (`VM_BIND` replaces and splits what is
bound, single-page repeats too), queues (a render queue each: vertex,
fragment and compute work queues), binary and timeline sync objects,
`GEM_BIND_OBJECT`, `GET_PARAMS` (the Rust driver's values: soft faults,
64 commands a submission, 16 attachments), `GET_TIME`. No PRIME, no sync
files. A submission waits for its input fences, then all its commands go
to the firmware; the driver's thread retires jobs when their stamps are
reached (the firmware's event "flag") and signals their fences. The
compute command (Mesa reads compressed render targets back and makes
mipmaps with it) and the explicit barriers between commands are the Rust
driver's; the tiler heap grows from its statistics before a render. A
team that exits or is killed has its jobs finished, then everything of
its file taken down. With the driver off, or its firmware not started or
crashed, the device does not answer and Mesa uses softpipe.

**Mesa.** `tools/apple-silicon/mesa/build.sh` builds Mesa 25.3.6 with the
`asahi` and `softpipe` Gallium drivers on the ROCK 5's pinned Haiku Mesa
port (its sysroot, cross file, libglvnd and patched source, as the Pi's
build does) with `mesa-haiku-asahi.patch`: a libdrm stand-in
(`include/xf86drm.h`), buffers mapped by the driver, fences as sync
object snapshots, Haiku's EGL taking the GPU where the device comes up.
The asahi driver's OpenCL C library is precompiled at build time by the
host's `asahi_clc`, which the script builds once (LLVM 18, libclc and
SPIRV-LLVM-Translator of the build server). The result,
`/mnt/HaikuWork/apple-silicon/mesa/out/agx-mesa`, is a trial directory:

	scp -r -F state/ssh_config /mnt/HaikuWork/apple-silicon/mesa/out/agx-mesa m1air:/boot/home/
	# on the Mac, the driver on ("enable true" in its settings, a restart):
	cd /boot/home/agx-mesa
	./run ./agxgl tri 1000                # agxtri's triangle, 1000 times
	./run ./agxgl scene 300 1024 768      # textured, lit torus, depth, RTT, blending
	HAIKU_AGX_DEVICE=softpipe ./run ./agxgl scene 10 1024 768   # this Mesa's softpipe
	./run /boot/system/non-packaged/demos/GLTeapot   # in a window (next section)

`agxgl` (`tools/apple-silicon/mesa/agxgl.c`) builds unchanged on Fedora
(`gcc -O2 -ffp-contract=off -o agxgl agxgl.c /usr/lib64/libEGL.so.1
/usr/lib64/libGLESv2.so.2 -lm`): every frame is read back with
`glReadPixels()` and hashed, so the pixels of both systems can be
compared (`AGXGL_LIST=1` lists every frame's hash). Its sine and cosine
are its own: with the C libraries' the two systems fed the GPU vertices
that differed in the last bit and some frames differed.

**What was seen (2026-12-03, M1 iMac, firmware 13.5.0; Fedora 7.2.12-402
with Mesa 26.2.5 as the reference, air/OS with Mesa 25.3.6):**

| | Fedora | air/OS as a hypervisor guest | air/OS natively (full image, SSD) |
| --- | --- | --- | --- |
| `GL_RENDERER` | Apple M1 (G13G B1), ES 3.2 | Apple M1 (G13G B1), ES 3.2 | the same |
| `tri` (64x64, FNV-1a) | d1d71333 | d1d71333, 1,000 and 10,000 runs all equal; 0.31 ms a run (`nocompress`), 0.47 ms (with compute) | d1d71333, 1,000 + 1,000 + 2,000 runs all equal; 0.30 / 0.45 ms |
| `scene 300 256 256` (all frames) | 44ed3450, 926 to 1,120 frames/s | 44ed3450, 1,156 to 1,198 frames/s | 44ed3450, 1,170 frames/s |
| `scene 120 1024 768` | 6a5e173a, 181 frames/s | 6a5e173a, 187 | 6a5e173a, 186 |
| `scene 3000 1024 768` | 220254b6, 195 | 220254b6, 188 | 220254b6, 187 |
| `scene 1000 512 512` | 8274a663, 500 | 8274a663, 489 to 490 (three processes at once) | 8274a663, 483; 473 (with three others) |
| finer torus (120,000 triangles), 300 frames 1024x768 / 2048x1536 | abf8707e / c44efe7e, 191 / 53 frames/s | | abf8707e / c44efe7e, 178 / 52 (the tiler heap grew) |
| softpipe, `scene` 256x256 / 1024x768 | | 72 / 8.6 frames/s | 72.5 / 8.5 |

- **Frames per second** include reading every frame back (a copy by the
  CPU; 3 MB a frame at 1024x768): the GPU itself is far faster. With
  only the last frame read (`AGXGL_READ_EVERY=0`) natively: 3,775
  frames/s at 1024x768 (Fedora 7,360), 2,751 at 2048x1536, 764 at the
  panel's 4480x2520 (Fedora 729; with every frame read there: 14.7 and
  15.3). Small frames show the cost of a submission on air/OS: about
  0.13 ms each (two a frame) against Linux' 0.07 ms; where the GPU's work
  is large the two are equal. Against softpipe at 1024x768: 22 times
  with the read back, 440 times without.
- **One native restart hung** (`shutdown -r` after the session's tests:
  the network answered pings, sshd and `mcp_server` were gone, 22 W, for
  9 minutes; the last syslog line "bcm4377: function level reset", as in
  every restart). A power cycle brought Fedora back, the SSD's reference
  ranges were as before. Not seen again: restarts after a GL run and
  after the same sequence of kills and panel-sized renders came back in
  53 s each. Cause unknown then; one that matches it, a crash on SIGTERM in
  the registrar's fourth phase, is fixed (2026-12-03, "Restart safety
  net"), and a restart that still hangs now ends in a reset.
- **Stable**: no firmware crash, fault or timeout in about 360,000 jobs
  over four boots (three as a guest, one natively); 20 runs of 300
  frames at 1024x768 natively gave the same 96777c2b each, Fedora's
  value; the panel's size too (60 frames of 4480x2520: cc70dd3e, as
  Fedora's).
- **Teams that die**: `kill -9` of a process rendering at 1024x768
  without reading back (so that frames queue on the GPU), 5 times as a
  guest and 10 times natively: each time the file closed with 1 to 3 jobs
  in flight, which were finished, then its 51 buffers, VM and queue
  taken down in 1.1 to 2.2 ms (`apple_agx: file ... closed` in the
  syslog); the next process rendered exactly.
- **No leaks**: before the first client 52 GPU objects and 10 UAT table
  pages; after it 54 and 11 for the rest of the boot (the event stamps
  and the "gpu-ro" heap's first block stay), through hundreds of
  processes, the kills and runs of three and four processes at once. The
  report's last line (`tail -1 /dev/graphics/apple_agx/0`) shows clients,
  jobs, tiler heap growths, GPU objects, UAT tables and faults.
- **Off by default**: the full image without the driver's settings file
  publishes no device; the system's OpenGL and the trial directory's
  both draw with softpipe.

### On screen (milestone 4)

**How.** BGLView (libglvnd's `libGL.so.1`) asks EGL for a desktop OpenGL
context and a window surface; Haiku's EGL in this Mesa draws into a
colour buffer on the GPU and, at every `eglSwapBuffers()`, reads it
back through Gallium's `texture_map()` (the GPU copies it to linear
memory) into a new `B_RGBA32` bitmap that the view draws: the ROCK 5's
bitmap path (`haiku_present_texture`). Nothing of it is Apple's; the
app_server copies the bitmap to the boot frame buffer as any other.

**Which Mesa.** This Mesa is an EGL vendor of its own
(`libEGL_asahi.so.0`; `libEGL_mesa_asahi.so.0` since milestone 5). libglvnd asks the vendors in order for a display
and takes the first that offers one; this one offers a display only
where `/dev/graphics/apple_agx/0` answers `DRM_IOCTL_VERSION` (the
driver on, its firmware running: not `start false`, not crashed), and
otherwise none, without an error, so libglvnd goes on to the next
vendor, the system's Mesa (softpipe). The trial directory's `run` lists
its vendor first and then the system's vendor files; the full image
with `APPLE_AGX_MESA` (`build.sh image`, `tools/apple-silicon/
UserBuildConfig`) has `05_mesa_asahi.json` before the image's
`10_mesa_panfrost.json`, so every program uses the GPU where the driver
runs, with no trial directory. `HAIKU_AGX_DEVICE=none` leaves the GPU
out, `HAIKU_AGX_DEVICE=softpipe` draws with this Mesa's own softpipe
(for comparisons). The check is made once per process, at its first
`eglGetDisplay()`: a device that goes away later is seen at the next
start.

`HAIKU_EGL_STATS=<s>` (this Mesa) prints, every `<s>` seconds, a window
surface's frames per second and the mean time of `eglSwapBuffers()`, of
its wait for the previous frame's fence, of the presentation and of the
read back in it (`map`): the instrumented frame rate. The lab's tools
in the trial directory:

	./run /boot/system/non-packaged/demos/GLTeapot
	./run ./GLInfo                       # (from airos-ci's arm64 inputs: apps/GLInfo)
	./glbench.sh gpu 5 296x269 1024x768  # GLTeapot's rate per view size (hey resizes it)
	./glbench.sh softpipe 5 296x269 1024x768
	./glsoak.sh 60                       # an hour of GLTeapot and window churn
	./wsswitch <n>                       # make workspace n the current one

**What was seen (2026-12-03, M1 iMac natively from the SSD, full image
of hwtest with `APPLE_AGX_MESA`, firmware 13.5.0):**

- **GLInfo**: "Apple M1 (G13G B1)", "4.6 (Compatibility Profile) Mesa
  25.3.6": desktop OpenGL 4.6 (and ES 3.2). With the driver off the same
  binary, through the image's own libraries, shows "softpipe", "3.3
  (Compatibility Profile) Mesa 25.3.6 (git-d8bd4afaf6)": the image's
  Mesa, reached through libglvnd's next vendor.
- **GLTeapot** in a window on the GPU, by the trial directory and by the
  image's own files (the Deskbar's GLTeapot uses the GPU once the driver
  is on). The picture: `run/agx/m4-glteapot-gpu.png` (three GLTeapots
  and GLInfo, during the soak).
- **Frame rate** (`glbench.sh`, frames per second of the application,
  each a mean over 5 s; the view's size in pixels: the desktop is at
  200 %, so the view is half the size it has on the panel and the
  app_server scales it):

  | view | GPU | swap / of it present / of it read back | softpipe (same Mesa) |
  | --- | --- | --- | --- |
  | 296x269 (GLTeapot's own) | 1,806 to 1,813 | 0.31 / 0.22 / 0.15 ms | 328 to 329 |
  | 640x480 | 1,472 to 1,476 | 0.44 / 0.35 / 0.18 ms | 177 to 179 |
  | 1024x768 | 954 to 958 | 0.77 / 0.67 / 0.27 ms | 88 |
  | 1025x1000 (GLTeapot's largest) | 796 to 813 (once 480 to 575) | 0.95 / 0.84 / 0.28 ms | 60 to 66 |

  The image's Mesa (softpipe) shows 332 on GLTeapot's own counter at
  296x269. The GPU's frame is mostly the presentation: the read back
  (the GPU's copy to linear memory, waited for) and the CPU's copy into
  a new bitmap; the render itself is small. A bitmap filled again
  instead of a new one each frame was tried: no faster. Three GLTeapots
  at once: 1,425 to 1,580 each.
- **Windows**: resized (`hey ... set Frame`: the benchmark's sizes and
  the soak's 1,764 random ones up to 1000x850), minimised and restored, moved to another workspace and
  back, several GLTeapots and GLInfo at once, closed and started again,
  killed: each went on drawing or came back drawing. A window just
  uncovered can show white for a moment before its next frame.
- **Soak** (`glsoak.sh 60`): two GLTeapots for the whole hour (1,545 and
  1,569 frames/s at 800x578 and 600x478 in the last minute, as in the
  first) and 441 cycles of a third GLTeapot and GLInfo started, resized
  four times, minimised, restored, sent through a workspace switch and
  quit (88 of them killed with `kill -9`): 15.5 million jobs, no
  firmware crash, fault or timeout, no apple_agx line in the syslog but
  the kills' "closed" lines (1 job in flight each time). Everything
  closed, the driver's counts were back where they were before: 1
  client (the reader), 54 GPU objects, 11 UAT tables, 0 faults.
  The system's used memory (`sysinfo -mem`) grows by about 0.3 MB a
  cycle and stays after the windows close (the hour: 588 MB before, 673
  after); ten minutes of the same churn on this Mesa's softpipe left the
  same (+22 MB on the GPU, +25 MB on softpipe, 73 cycles each): not the
  GPU's (kernel slabs, cached stacks, the app_server's client heaps).
- **Failure path**: with the driver off (no settings file, the default)
  there is no device, and with `start false` the device is published but
  its firmware not started, so it answers no request (as after a crash:
  every request but the statistics returns ENODEV): both times GLInfo
  and GLTeapot, from the image's files and from the trial directory,
  drew with the image's softpipe ("softpipe", "3.3 ... (git-d8bd4afaf6)",
  323 frames/s on GLTeapot's counter). A crash while programs draw was
  not provoked (`crash_test` crashes the firmware at its start).
- Four restarts (`shutdown -r`) in the session came back; #270 not seen.

### Into the screen, and Summit (milestone 5)

**How.** The GPU copies a finished frame straight into the boot frame
buffer, the one the app_server draws on (`framebuffer` driver; iBoot's,
4480x2520 at 30 bits a pixel: `B_RGB30`, blue, green and red from bit 0;
`apple_dcp` keeps it as its layer). `apple_agx` hands it out as a buffer
object (`APPLE_AGX_HAIKU_NR_FRAME_BUFFER`, ABI 2: it is physically
contiguous and 16 KiB aligned, so the UAT maps it as it is; it is never
freed or mapped for the CPU), and Mesa binds it into its VM as a shader
storage buffer. One compute dispatch (`egl_haiku_agx_present.c`) copies
each visible rectangle of the frame into it, pixel by pixel in its own
format (each 8-bit channel made 10 bits as the app_server's
`_CopyToFront()` does), enlarged on the way where the desktop is scaled
(nearest at 200 %, filtered at fractional scales): outside the
rectangles the frame buffer holds other windows, and a render target's
tile store would write whole tiles over them. A helper thread waits for
the copy's fence and reports it done. The GPU's mappings of user memory
are uncached for it, so no line next to a rectangle is written back.

- **BGLView** (GLTeapot, any OpenGL window in a `BDirectWindow`): libGL's
  `haiku_glview_api` (the x86 and Raspberry Pi direct present of
  haiku#109) says where the view is on the screen and what of it can be
  seen; Mesa copies the frame there. libGL took `B_RGB32`/`B_RGBA32`
  frame buffers only: version 2 of that interface
  (`accept_formats()`, airos-works/libglvnd branch `apple-m1-rgb30`) lets
  a driver that writes the frame buffer's own format say so, and the
  app_server now tells direct windows that a `B_RGB30` frame buffer has 32
  bits a pixel (it said 0, "unknown colorspace"). The app_server's own
  copy of the screen is left out of date there, as libGL says
  (`MarkDrawingBitsStale()`); the app_server takes those pixels from the
  frame buffer when it moves a window or reads the screen, converting
  `B_RGB30` back to 8 bits (`HWInterface::RefreshStale()`). The next
  swap waits for the copy. Not in a direct window, or with
  `HGL_NO_DIRECT_PRESENT=1`, frames go through the bitmap as before.
- **Summit**: Summit's web process composites each page with
  TextureMapper on the GPU and hands the frame to
  `summit_haiku_present_framebuffer()` (and `_wait_idle`, `_release`,
  `_version` = 1), as the image's other Mesas (Zink, the Pi's V3D, the
  ROCK 5's Panfrost) export them. Summit looks for them in the first
  library whose name has `libEGL_mesa` in it, so this Mesa's library is
  now `libEGL_mesa_asahi.so.0` (libglvnd loads `05_mesa_asahi.json`'s
  library before the image's `libEGL_mesa.so.0`). The app_server's copy
  of the screen is its heap's memory, not 16 KiB pages the GPU could
  map: the same dispatch copies the rectangles into a staging buffer,
  which the helper thread copies into it once the GPU is done (so the
  software cursor and window moves see the page). `HAIKU_AGX_DIRECT_PRESENT=0`
  refuses (Summit then reads frames back), `HAIKU_AGX_PRESENT_TRACE=1`
  prints where a present's time goes.
- **Several GL contexts in one process** (WebKit's WebGL and compositor
  contexts): asahi waited for a buffer another context wrote through a
  sync file it then "stashed" the batch's fence in; there are no sync
  files on air/OS, and the web process asserted on the WebGL Aquarium.
  Such buffers are now waited for by their writer's sync object only.
- **The UAT's page tables** come from chunks of 2 MiB (128 tables) that
  are added when needed, up to 32: a GL process takes some 20 to 30
  tables, and with Summit's processes, the Aquarium and GLTeapots the
  fixed 128 ran out ("bind ...: Out of memory", then an assertion in a
  web process). The soak below used up to 208.
- **The shader disk cache** is on (64 MB, zlib, as on the Pi), keyed on
  the library's file (Haiku has no `dl_iterate_phdr()` for the build
  ID): `~/.cache/mesa_shader_cache/`. `MESA_SHADER_CACHE_SHOW_STATS=true`
  prints hits and misses at exit; `MESA_SHADER_CACHE_DISABLE=true` turns
  it off.

The lab's tools (`build.sh` builds them into the trial directory):

	./run ./glviewbench 296x269|1024x768|full [s] [periods] [vsync]
	                      # a BGLView's frames/s, and the processor time per
	                      # frame of the program, the app_server and all cores
	HGL_NO_DIRECT_PRESENT=1 ./run ./glviewbench ...   # through the bitmap
	./glbench.sh gpu 4 296x269 1024x768 1025x1000     # GLTeapot, as before

Summit was driven through its own MCP server (`SUMMIT_MCP=1`,
`SUMMIT_MCP_PORT=7790`, a token of the lab's; `frame_stats` with
`scroll=true` for a wheel burst, `graphics` for the compositor), and the
processor time of every team over each measurement read on the Mac
(`get_team_usage_info()`); the screen blanker was stopped before each
(it leaves direct windows without clips).

**What was seen (2026-12-03, M1 iMac natively from the SSD, full image
of hwtest, desktop at 200 %, firmware 13.5.0):**

- **GLTeapot** (`glbench.sh`, frames/s of the program; the image's
  GLTeapot with this Mesa and the patched libGL):

  | view | bitmap (milestone 4) | into the screen | swap, into the screen |
  | --- | --- | --- | --- |
  | 296x269 | 1,812 | 2,528 | 0.16 ms |
  | 1024x768 | 963 | 1,366 | 0.48 ms |
  | 1025x1000 | 800 | 1,153 | 0.58 ms |

- **What a frame costs the processor** (`glviewbench`, a lit torus of
  6,000 triangles, three periods of 5 s each, all equal to 1 %):

  | view (panel pixels) | bitmap: frames/s; ms a frame program / app_server / all cores | into the screen: the same |
  | --- | --- | --- |
  | 296x269 (592x538) | 2,653; 0.15 / 0.38 / 0.54 | 2,973; 0.24 / 0.00 / 0.27 |
  | 1024x768 (2048x1536) | 1,337; 0.26 / 0.75 / 1.02 | 1,307; 0.41 / 0.00 / 0.45 |
  | whole screen 2240x1260 (4480x2520) | 675; 0.68 / 1.49 / 2.20 | 440; 1.05 / 0.00 / 1.13 |
  | 1024x768, softpipe | 47; 21.3 / 7.0 / 28.3 | |

  Through the bitmap the app_server spends a whole core at the larger
  sizes (1.49 ms x 675 frames/s), so the program's rate there is not
  what reaches the screen; into the screen every frame does, and the
  processor's share halves. The whole screen is the GPU's limit: the
  render plus a copy of 10.8 million pixels (45 MB written) take about
  2 ms (`HAIKU_AGX_PRESENT_TRACE`: 1.96 ms from submission to done);
  without the swap waiting for the copy (`HAIKU_AGX_PRESENT_THROTTLE=0`)
  489 frames/s. The program's own kernel time grows with the waits
  (0.8 ms a frame at the whole screen, 0.18 at GLTeapot's size): not
  explained yet. There is no vertical blank on this frame buffer
  (`BScreen::WaitForRetrace()` returns at once), so the swap interval 1
  does not limit the rate.
- **`gles2-draw-probe`** (Summit's GLES2 compositing probe,
  `apps/summit/tools/mesa-vm`): PASS on the GPU, "Apple M1 (G13G B1)",
  ES 3.2; a 1024x768 blended textured pass 0.27 ms (draw + finish), 0.55
  ms with the read back; softpipe 52.8 ms.
- **Summit** (summit 0.1.0~git20261130.2355 of the image, window over the
  whole screen: a 4460x2174 page):

  | | GPU, into the screen | GPU, frames read back (`HAIKU_AGX_DIRECT_PRESENT=0`) | softpipe (`HAIKU_AGX_DEVICE=none`) |
  | --- | --- | --- | --- |
  | WebGL Aquarium, 500 fish | 60.0 frames/s (p95 gap 19.7 ms); 0.59 cores, app_server 0 | 53.6 to 54.2; 1.27 cores, app_server 0.99 | 0.6 to 0.8; 1.02 cores |
  | Aquarium, 5,000 fish | 60.0 (p95 20.8 ms); 0.97 cores | 56.6 to 56.8; 1.73 cores, app_server 0.99 | 0.4 to 0.6 |
  | scrolling a long Wikipedia page (three wheel bursts of 1.5 s) | 58.0, 58.7, 60.0 frames/s; 0.20 to 0.83 cores, app_server 0 to 0.02 | 34 to 47; 0.24 to 1.07 cores, app_server up to 0.62 | 37 to 44 (gaps to 208 ms); 0.45 to 1.16 cores |

  Summit's compositor renders a frame in 0.8 to 1.2 ms (median) on the
  GPU. Its page canvases stay on the processor ("GPU canvases are
  untested on Apple M1": Summit's own choice, `SUMMIT_SKIA_GL_CONTEXT=1`
  forces them). The present's dispatch takes 0.6 to 0.75 ms of the
  compositing thread (the submission waits in the kernel for the frame's
  render), the copy into the app_server's copy 0.1 to 1.4 ms of the
  helper thread (a whole 4460x2174 page about 4 ms).
- **Soak** (an hour, `run/agx/m5-soak.txt` in the lab tree): Summit over
  the whole screen with five tabs (the Aquarium with 500 and with 1,000
  fish, three long Wikipedia pages); every 29 s the next tab selected and
  a scroll burst measured, every tenth a reload and a `glviewbench`
  window at the same time (12 of them). 126 cycles: 56.0 to 60.7 frames/s
  in the bursts (mean 60.0, longest gap 49 ms), 833,535 GPU jobs, no
  fault, timeout or firmware crash, no `apple_agx` line in the syslog but
  the table pool's growth, no crash report from Summit; the UAT's tables
  between 183 and 208 (two chunks), the GPU objects back to 306 at the
  end with Summit's seven files open. Before the table pool grew, the
  same run lost two web processes in its first minute.
- **Shader cache**: compiled shaders in `~/.cache/mesa_shader_cache` (117
  files, 3 MB after the soak); after a restart `gles2-draw-probe` and
  `glviewbench` had only hits (12 + 3 and 5, no misses; with an empty cache
  3 and 5 misses).
- **Idle**: the firmware switches the GPU off by itself about a second
  after the last job (`power: GPU off, last off 910 ms ago` after a
  `glviewbench` run; the report's `hwdata_a.pwr_status` 4 and `gpu_idle`
  1), and the system's power is back to its idle value within 3 s. The
  SMC's total system power (PSTR, once a second, screen blanker stopped,
  140 nits) at the idle desktop: **19.57 W with the driver on** (GPU off
  for 187 s, 120 samples, 19.53 to 19.67) and **19.56 W with the driver
  off** (100 samples, 19.52 to 19.66): the same. Rendering over the whole
  screen: 27.4 W. The firmware log channel said nothing (levels 0 to 5
  all 0), no crash.
- Every restart of the session came back (seven `shutdown -r`, three of
  them with the driver on after GPU work); #270 was not seen. With the driver off
  `gles2-draw-probe` and GLTeapot drew with the image's softpipe.

### Shipping (milestone 6)

**How it is built.** The Mesa of the image is no longer a local build:
airos-works/mesa has a branch `airos-25.3.6-asahi` (the native Panfrost
commit of `airos-25.3.6`, the base `mesa-haiku-asahi.patch` applies to;
that branch's hgl build race and program name fixes; the patch as the
five commits of milestones 3 to 5; a copy of `apple_agx_haiku.h` in
`include/`, so that no Haiku tree is on the include path). airos-ci pins
it (`forks/forks.lock.json`, `mesa-asahi`) and its arm64 GL build
(`deps/build-gl.sh`, which every ROCK 5 and Pi image build and the
dependencies workflow run) builds `asahi_clc` for the host once, then the
library, and stages `libEGL_mesa_asahi.so.0` and `05_mesa_asahi.json` as
`image-inputs/arm64/apple-agx`; an arm64 image build copies them into its
inputs (`apple-agx`, `AIROS_CI_APPLE_AGX`). No CI image carries them.
The Apple image (`@apple-airos`) needs them: `tools/apple-silicon/UserBuildConfig`
takes `AIROS_CI_APPLE_AGX` (or `APPLE_AGX_MESA`, a directory with the same
two files, or `none`) and stops the build without. The build refuses the
asahi Mesa (a warning; the other boards' GL goes on) when the branch's
`apple_agx_haiku.h` is not the Haiku tree's. `tools/apple-silicon/mesa/build.sh`
stays, for a Mesa under work; a change to the patch goes to the branch too.

**The driver** is on by default (`enable false` switches it off). It
checks the device tree before it starts anything: firmware compatibility
13.5.0 and the registers, mailbox and reserved memory it needs, else "not
used: ..." in the syslog and no device; the compatible is
`apple,agx-t8103`, and a GPU that is not a G13G (ID registers) gets a
device that answers no request. Mesa's vendor then offers no display and
libglvnd goes on to the image's Mesa.

**What was seen (2026-12-03, M1 iMac natively from the SSD, full image of
hwtest 82a879aac6 with the driver's default on, no `apple_agx` settings
file; the image's inputs: airos-ci's arm64 staging of 2026-12-03 with the
GL stack and `apple-agx` from `deps/build-gl.sh`, whose library is byte for
byte the one CI's run of airos-ci e4beccd staged):**

- At start the driver came up by itself ("initialized", firmware 13.5.0);
  `gles2-draw-probe`: "Apple M1 (G13G B1)", PASS; Summit composited on the
  GPU and presented into the screen; 115 packages; nothing of the earlier
  trial setup on the disk (`~/agx-mesa`, the patched libGL in
  `system/non-packaged/lib`, `~/ci-libs`).
- **Soak, two hours** (`run/agx/m6-soak.py`, `m6-soak.txt` in the lab
  tree): Summit over the whole screen with five tabs (the Aquarium with 500
  and with 1,000 fish, three long Wikipedia pages); every 29 s the next tab
  selected and a scroll burst measured (`frame_stats`), the driver's report
  read; every fifth cycle a GLTeapot started, two cycles later quit (50
  times); every tenth a reload and a `glviewbench` window at 1024x768 for
  5 s (24 times); every 7 minutes one of the Aquarium tabs reloaded (13
  times). 249 cycles: 55.3 to 60.7 frames/s in the bursts (mean 59.9,
  median p95 gap 16.8 ms, longest gap 54.1 ms), 11,625,617 GPU jobs, no
  fault, timeout or firmware crash, no `apple_agx` line in the syslog
  (the table pool had grown to two chunks before the start), no crash
  report or lost web process; the UAT's tables between 190 and 214, GPU
  objects at most 1,319 and back to 293 at the end with Summit's seven
  files open (306 at the start).
- **Restarts** (`run/agx/m6-restarts.txt`): four `shutdown -r` after GPU
  work (`gles2-draw-probe` and a GLTeapot each time), back in Fedora in 52
  to 53 s and in the install again 62 to 63 s later, the driver
  initialized every time; two more around the off switch (`enable false`
  in the settings: "off", no device, `gles2-draw-probe` PASS on the
  image's softpipe; the file then removed). #270 was not seen.
- **Elsewhere** (`tools/apple-silicon/qemu-image-test.sh`, an arm64 QEMU,
  the same image): no `apple_agx` line, no device; GLES drawn by the
  image's Mesa (`GL_RENDERER=softpipe`, "Mesa 25.3.6 (git-d8bd4afaf6)",
  the Panfrost build): the asahi vendor offered nothing.
- The SSD's 14 reference ranges outside the partition unchanged
  (`run/agx/sentinels-m6-start.txt`, `-end.txt`).

### Failures while programs draw, buffers in runs, time stamps (2026-12-04)

**Failures while programs draw.** What happens to the programs drawing
when the GPU faults, times out or its firmware crashes, and how the lab
makes each happen on purpose. The switches are in the driver's settings
(the list at the top of "The GPU"): `lab_faults true` lets `agx_tool
inject` arm a failure for a coming submission (of one team, or anyone's),
`inject_timeout_after <n>` / `inject_crash_after <n>` arm one for the
n-th submission of the boot without a tool, `fault_control 0` gives hard
faults instead of the soft ones Linux and macOS use. No lab build is
needed; nothing of it happens unless the settings say so.

- **A GPU timeout or fault** (`agx_tool inject timeout <team>`: one render
  of that team gets its vertex stream at an address its VM has nothing
  at). The driver marks the work the firmware still waited on as failed
  (Globals' pending stamps, as `gpu.rs`' `mark_pending_events()`) and
  loses the queue that caused it, found by the fault's VM slot or the
  timeout's event slot; the firmware is resumed. A lost queue's later
  submissions are refused (ECANCELED), their output sync objects signaled
  with the error, so nothing waits for them; Mesa then reports a lost
  context (`glGetGraphicsResetStatus()`: guilty) and draws nothing more,
  its swaps paced at 60 a second (airos-works/mesa `airos-25.3.6-asahi`
  b404fdf6). The other queues go on.
- **A firmware crash** (`agx_tool inject crash <team>`: a render's vertex
  work item at an address of the firmware's half where nothing is
  mapped; the firmware reads it and crashes). Apple's firmware cannot be
  started again without a reset of the Mac, so the GPU is lost until the
  next restart: every job fails with ENODEV; `DRM_IOCTL_VERSION` and
  `QUEUE_CREATE` answer ENODEV (new programs draw with the image's
  softpipe, Mesa makes no new context on the GPU instead of asserting);
  submissions are refused and their sync objects signaled; everything
  else (buffers, binds, sync objects, closes) still answers, so that the
  programs already drawing go on without the GPU (Mesa asserts on most
  errors). Their Mesa reports the reset as "unknown". The same happens
  when no job finishes for `watchdog` seconds (30) with jobs in flight:
  a firmware that stopped answering (not provoked).
- **The watchdog's first look** (airos-works/haiku#332): a third of the
  way (10 s without a finished job) it logs which work is stuck ("no job
  finished in 10 s with 1 in flight: team 812, queue 3, compute job of 1
  commands, 10012 ms old; slot 9 stamp ... (firmware ...), wants ...;
  ring: job ends at 5, firmware read 5, done 4, written 5; 1 stamps
  pending, halted 0, GPU on"): the firmware's read pointer short of the
  job's end means it never took the job, at it with no stamp means the
  GPU (or the firmware) is at it. A firmware halted without the fault or
  timeout event that says so is handled as if the event had come (the
  stuck queue is lost, the firmware resumed); a job the firmware never
  took has its work queue announced again (pipe message and doorbells,
  as at submission). Only when nothing moves until the limit is the GPU
  lost, with the description in the reason. The report counts stalls,
  work queues announced again and halts without an event.
- **Vulkan programs learn of a loss** (#332): honeykrisp asserts on any
  submission the driver refuses, so a lost GPU used to abort a Vulkan
  program at its next `vkQueueSubmit()` (the watchdog had signaled its
  fences: `vkWaitForFences()` succeeded). Sync object waits with
  `WAIT_FOR_SUBMIT`, which Mesa's Vulkan runtime always uses and its GL
  driver never (GL asserts on a failed wait), now fail once the GPU or a
  queue of the file is lost (ENODEV, EIO, ECANCELED) or a job waited for
  failed: `vkWaitForFences()` and `vkGetFenceStatus()` return an error.
  vulkan.neural asks a fence that is signaled for good before every
  submission and runs on the CPU when that fails. honeykrisp itself still
  asserts when it submits after a loss (`queue_submit_single()` in
  `hk_queue.c`: `assert(0)` on a failed `DRM_IOCTL_ASAHI_SUBMIT`); it
  should return `VK_ERROR_DEVICE_LOST` there (the Mesa fork's part).

What was seen (M1 iMac natively, full image of hwtest 63e4974609 and
later, Summit's WebGL Aquarium and GLTeapot drawing; `run/agx/rob/`):

| | GLTeapot (the culprit) | Summit (the Aquarium) | after |
| --- | --- | --- | --- |
| timeout injected into GLTeapot (soft faults) | the firmware's timeout event at once, with the fault register (unmapped read at 0x3e00000000, its VM slot); its queue lost with EIO, 1 job failed; Mesa: "the context is lost"; window shows its last frame | 60 frames/s throughout | GLTeapot quits cleanly; the driver's objects back to 54, UAT tables 11 |
| timeout injected into Summit's web process | | one of the web process' queues lost (by the timing the WebGL context's); Summit's frame statistics stay at 60 frames/s; after a reload of the tab no submission is refused any more (a new context) | |
| the same with `fault_control 0` (hard faults) | the same: the firmware reports it as a timeout event with the fault register, queue lost, resumed | 60 frames/s; GL and WebGL drew normally with hard faults for the minutes tried (this ran before GET_PARAMS stopped offering soft faults with `fault_control 0`: Mesa still thought it had them; not run again since) | |
| firmware crash injected into GLTeapot | crash report of nine entries; "the GPU is lost (the firmware crashed): 2 jobs failed"; GLTeapot keeps running (paced, about 60 refused submissions a second) and quits cleanly | Summit and its web processes stay; its compositor sees the reset and tries to make a new context about 24 times a second for good (airos-works/summit#356); the page stops drawing | `gles2-draw-probe` started after the crash: PASS on softpipe (53.6 ms a frame); `shutdown -r` to Fedora in 53 s, no restart watchdog report |

Before contexts were refused after a crash, Summit made about 300 new
contexts in 12 s (each a queue the firmware would never run), the
private heap ran out (freed objects there wait for a firmware cache
flush that never comes) and both web processes aborted on Mesa's
assertion. Now a crashed GPU's freed objects are collected without a
flush (nothing reads them any more), and no queue is made.

**Buffers in 16 KiB runs** (the plan's 4.3, option 1 without a pool of
its own: the page allocator is the pool). A buffer object is made of
physically contiguous, 16 KiB aligned runs as large as the page
allocator has them, up to `bo_run_kib` (2 MiB), halving down to 16 KiB
where a size is not found (`agx_memory.cpp`). A size that was not found
is not tried again for 2 s: a search that fails walks the whole page
array under the allocator's lock. The runs are mapped as one kernel
area (`vm_map_physical_memory_vecs()`, a device cache, cached like any
RAM), which MAP_BO clones into the teams, and into the UAT run by run;
the pages go back to the allocator only when no area maps them any more
(the cache's area list, which also has clones a `fork()` made). The boot
frame buffer's buffer is as it was. `agx_tool fragment <MiB>` takes that
much free memory in runs of 32 KiB and keeps one page of each (in its
middle): what is left free there has no aligned run longer than 16 KiB.

- **Pixels**: `agxgl` frames equal to Fedora's with the default runs and
  with `bo_run_kib 16` (every buffer in 16 KiB runs): `tri` d1d71333,
  `scene 300 256 256` 44ed3450, `120 1024 768` 6a5e173a, `3000 1024 768`
  220254b6, `1000 512 512` 8274a663, `60 4480 2520` cc70dd3e, at the
  same rates as before; Summit's Aquarium at 60 frames/s and GLTeapot
  with every buffer in 16 KiB runs (574 buffers, 269 MiB, in 910 runs).
- **Stress under fragmented memory** (`agx_tool fragment 12288`: 12 GiB
  cut, 1.5 GiB held; then `agx_tool alloc 2048 600 runs`: up to 2 GiB of
  buffer memory live, buffers of 16 KiB to 64 MiB, a third freed whenever
  2 GiB are reached, every run checked for alignment and for cleared
  pages; Summit's Aquarium and GLTeapot drawing all along): 1,634,627
  allocations (2.9 TB) in 10 minutes, none failed, none misaligned or not
  cleared, 94 runs per allocation, 331 us mean, 78 ms at most (a 64 MiB
  buffer in 4,096 runs), 5.5 % over 1 ms; Summit at 60 frames/s at every
  look (every 25 s); afterwards, still fragmented, `agxgl` `tri`,
  `scene 120 1024 768` and `scene 60 4480 2520` equal to Fedora's. The
  old scheme (one contiguous run, `agx_tool alloc 2048 60`) under the
  same fragmentation: 180 of 14,355 allocations failed, never more than
  272 MiB live, 4.0 ms mean.
- **A hang on the way**: the first version tried 2 MiB first for every
  buffer, and each failed search walked the page array twice under the
  allocator's lock; natively the Mac stopped answering about 3 minutes
  into the same stress (33 W, nothing in the syslog), as a hypervisor
  guest the stress finished (30,864 allocations, 19.4 ms mean, 173 ms at
  most). Not seen again since sizes that were not found are remembered;
  the cause (most likely everything else starved of pages) is not
  proven (airos-works/haiku#287).

**User time stamps** (timer queries: GL's `ARB_timer_query`, WebGL's
`EXT_disjoint_timer_query`). A render or compute command that names time
stamp objects gets the firmware's time stamp operations in its micro
sequences (`microseq.rs`, before and after the wait for its pipe); the
firmware writes them into an object of the job, which the driver copies
into the user's `GEM_BIND_OBJECT` range when the job is done. No user
memory is mapped into the firmware's half. Found on the way: the
firmware writes user time stamps only inside its window for them
(0xffffffae10000000, `gpu.rs`' `IOVA_KERN_TIMESTAMP_RANGE`; an object
elsewhere stayed zero), and writes nanoseconds there (the counter's
ticks times 125 / 3: GET_TIME's base), while its own time stamps (the
`timestamp_pointers` of every command) are counter ticks. `agxgl` with
`AGXGL_TIMER=1` times each frame with `GL_TIME_ELAPSED_EXT` and a
`GL_TIMESTAMP_EXT` against `glGetInteger64v(GL_TIMESTAMP_EXT)`:

| | Fedora (Linux 7.2.12, Mesa 26.2.5) | air/OS |
| --- | --- | --- |
| `scene 300 1024 768`: GPU time a frame | 169.1 us (156.5 to 1,685.6) | 170.4 us (157.3 to 735.2) |
| `scene 100 4480 2520` | 1.738 ms (1.416 to 3.296) | 1.597 ms (1.415 to 1.623) |
| `GL_TIMESTAMP_EXT` after `glGetInteger64v()`'s | +333 to +19,666 ns | +333 to +112,916 ns |

**After all of it** (image of hwtest d595f5ea85, default settings but
`lab_faults true`): GLTeapot 2,497 frames/s at its size (milestone 5:
2,528), the Aquarium at 60 frames/s, the GPU off a second after its last
job and the idle desktop at 18.35 W (120 samples of the SMC's PSTR,
16.72 to 19.97; milestone 5: 19.57 W at 140 nits). **Soak**, an hour
(`run/agx/m6-soak.py`, `run/agx/rob/soak-r7.txt`): Summit with six tabs
(the Aquarium with 500 and with 1,000 fish, three long Wikipedia pages,
a start page), every 29 s the next tab selected and a scroll burst
measured, every fifth cycle a GLTeapot started and two cycles later
quit, every tenth a reload and a `glviewbench` window: 125 cycles, 6.4
million GPU jobs, no fault, timeout or firmware crash, no `apple_agx`
line in the syslog, no crash report; 121 bursts at 59.3 to 60.7
frames/s (mean 60.0, longest gap 33.6 ms); the other four, each 3 s
after a reload of the 1,000-fish tab, had no frames yet (a reload tried
afterwards: 52 frames/s after 3 s, 60 after 9; the tab's next turn was
at 60 each time); UAT tables between 144 and 178, GPU objects 356 at the
end (707 at the start). Then a **firmware crash** with GLTeapot, `agxgl
scene` with timer queries and Summit drawing: GPU lost, 2 jobs failed;
GLTeapot and `agxgl` (its 3,000 frames finished, drawing nothing) went
on and ended cleanly, `gles2-draw-probe` started afterwards drew with
softpipe (PASS), and `shutdown -r` with Summit and seven web processes
still open came back in Fedora in 52 s.

### Vulkan (2026-12-04)

Mesa's asahi Vulkan driver, honeykrisp, runs on `apple_agx` as the GL
driver does: the same asahi UAPI, no new request. Vulkan 1.4.328 (Mesa
25.3.6's), "Apple M1 (G13G B1)", conformance version 1.4.0.0 as on Fedora.

**What it is made of.** arm64 has no HaikuPorts Wayland and no Vulkan
loader, so airos-ci builds them (`deps/build-gl.sh`, after the asahi GL
library) and stages them in `image-inputs/arm64/apple-agx/vulkan`, which
the Apple image takes (`tools/apple-silicon/UserBuildConfig`):

| file in the image | what | from |
| --- | --- | --- |
| `system/non-packaged/lib/libvulkan_asahi.so` | honeykrisp | airos-works/mesa `airos-25.3.6-asahi`, a second build with only the Wayland platform (the GL library stays without libwayland) |
| `system/non-packaged/add-ons/vulkan/icd.d/asahi_icd.aarch64.json` | its manifest, where the loader looks on Haiku | the build's, path changed |
| `system/non-packaged/lib/libvulkan.so.1` | Khronos' loader 1.4.367 | release tarball with HaikuPorts' patches (`find_paths()` for the manifests) |
| `system/non-packaged/lib/libwayland-client.so.0`, `libwayland-server.so.0` | libwayland | X547/wayland 149e9d7 (HaikuPorts' source) with air/OS's disconnect call |
| `system/non-packaged/lib/wayland-server-inproc.so` | Haiku's in-process Wayland server: an xdg-shell window per surface, wl_shm | airos-works/wayland-server `airos` |
| `system/non-packaged/bin/vulkaninfo`, `system/non-packaged/demos/vkcube` | Vulkan-Tools 1.4.367 | release tarball, a small Haiku patch |

A machine without the M1's GPU (or with `enable false`) has the files but
no device: honeykrisp's device list asks `/dev/graphics/apple_agx/0` for
its version and finds nothing. The Mesa changes for it
(airos-works/mesa 7905f4ce to 8c033ead): the Wayland WSI's Haiku fixes
from airos-amdgpu (haiku#111: wl_shm for hardware drivers, the wait for
the GPU before the copy, no FIFO spin); in `include/xf86drm.h` (the libdrm
stand-in) device enumeration (one platform device, the render node
`/dev/graphics/apple_agx/0`), `drmGetCap()`, `drmSyncobjQuery2()`; the
Vulkan runtime's and util's DRM code built on Haiku (Mesa's libdrm stubs
return `-ENOENT`, which is positive on Haiku: the runtime took it for a
device count); the driver's build identified by its file (no
`dl_iterate_phdr()`); no extensions that pass file descriptors of buffers
or sync objects (external memory/semaphore/fence fd, dma-buf, DRM format
modifiers) and no `VK_EXT_physical_device_drm`: `apple_agx` has neither
PRIME nor sync files. They are on the branch only:
`tools/apple-silicon/mesa/mesa-haiku-asahi.patch` (the GL trial
directory's) stays the GL patch of b404fdf6.

**Windows.** A Vulkan program draws into an xdg-shell window of the
in-process server: the GPU renders, blits the image into host memory,
Mesa's WSI waits for it and copies it into the window's wl_shm buffer,
the server draws that into its window (two processor copies, no zero-copy:
`apple_agx` cannot map a team's memory into the GPU, which needs physically
contiguous 16 KiB pages). FIFO is paced by the server's frame clock (60 Hz;
this frame buffer gives no blanks).

Two crashes of Wayland programs were the in-process server's
(airos-works/wayland-server 3929694): libwayland-client `dlclose()`s the
server in `wl_display_disconnect()` while its application and loopers live
on in the team, so the next look at the team's loopers (the accessibility
bridge's `dynamic_cast`, with `mcp_server` running) found unmapped vtables:
vulkaninfo, which connects and disconnects at once, crashed 5 times in 6;
the server now keeps itself loaded. And requests dispatched by the server
after the disconnect sent events into the freed display (vkcube crashed at
its exit): the client library now tells the server
(`wl_ips_client_disconnected`) and the server drops them. x86_64's
HaikuPorts libwayland-client does not make that call
(airos-works/haiku#288).

**Sparse binding.** honeykrisp offers sparse buffers and 2D images
(`sparseResidencyBuffer`, `sparseResidencyImage2D`, aliased, strict
non-resident reads); it maps a scratch page over everything unbound
(`DRM_ASAHI_BIND_SINGLE_PAGE`) and replaces mappings in place, which
`apple_agx` had. A user VM's mappings were a list every bind walked; they
are a tree by address now (hwtest 1ccd815a84), and the device's report
counts binds and their time.

**What was seen (M1 iMac natively from the SSD, full image of hwtest
a7b146f707 with airos-ci's staging of this branch; Fedora: Linux 7.2.12,
Mesa 26.2.5; `run/agx/vk/` in the lab tree):**

- `vulkaninfo`: "Apple M1 (G13G B1)", Honeykrisp, Vulkan 1.4.328,
  VK_KHR_wayland_surface with FIFO and mailbox, 131 device and 16 instance
  extensions;
  8 runs in a row end cleanly.
- **Frames equal to Fedora's** (`tools/apple-silicon/vulkan/vkagx`: 300 to
  1,000 textured, depth-tested, blended triangles four times a frame, the
  last frame's FNV-1a; a compute shader's 1M words checked):

  | run | air/OS | Fedora |
  | --- | --- | --- |
  | 100 frames 1024x768 | 82bf1ade, 2,389 frames/s, GPU 375 us a frame | 82bf1ade, 1,849, 426 us |
  | the same, 4x MSAA | 0662c506, 1,347, 676 us | 0662c506, 1,099, 777 us |
  | 30 frames 4480x2520, 1,000 triangles | cb93876b, 108, 9.14 ms | cb93876b, 107, 9.06 ms |
  | 200 frames 256x256, 50 triangles | e19c020e, 3,606, 185 us | e19c020e, 4,647, 111 us |
  | Fedora's llvmpipe (no Vulkan in software on air/OS arm64: no LLVM) | | 5a3bf926, 51 frames/s at 1024x768, 1.7 at 4480x2520 |

  (The smallest frames take longer on the GPU here than on Fedora; not
  looked at: firmware power settings are the first suspect.)
- **Windows** (`vkswap`, every presented frame looked for in the server's
  buffers; processor time of the program per frame):

  | | frames/s | presenting thread / whole program per frame | frames stale or torn |
  | --- | --- | --- | --- |
  | FIFO 1024x768 | 60.1 | 0.47 / 0.61 ms | 0 of 601 |
  | mailbox 1024x768 | 1,595 | 0.24 / 0.26 ms | 0 of 15,948 |
  | FIFO 1920x1080 | 60.1 | 0.56 / 0.70 ms | 0 of 601 |
  | mailbox 1920x1080 | 886 | 0.46 / 0.47 ms | 0 of 8,858 |
  | FIFO 2240x1260 | 60.0 | 0.66 / 0.78 ms | 0 of 601 |

  vkcube in a window, lit and textured as on Linux, 3 % of a core;
  Summit's Aquarium stays at 60 frames/s with vkcube and a vkswap window
  drawing at the same time.
- **Sparse** (`vksparse`, random binds/unbinds/rebinds, every block
  checked): all blocks right; a 64 MiB buffer, 114 binds a round: 0.59 ms
  per `vkQueueBindSparse` (Fedora 1.09; with the list 5.71); 1 GiB, 900
  binds: 4.41 ms (Fedora 11.49; with the list 160.8).
- **OpenGL unchanged**: `agxgl` frames as before (`tri` d1d71333, `scene`
  44ed3450, 6a5e173a, 220254b6, 8274a663, cc70dd3e), GLTeapot 2,500
  frames/s at its size, the Aquarium at 60.
- **Soak, an hour** (`run/agx/vk/vk-soak.py`, `vk-soak.txt`; the
  milestone 6 soak with Vulkan added): Summit over the whole screen with
  six tabs (the Aquarium with 500 and 1,000 fish, three Wikipedia pages,
  the start page), every 29 s the next tab and a scroll burst, GLTeapot
  started and quit every fifth cycle, a reload and a `glviewbench` window
  every tenth; and every cycle `vkagx` (its hash checked), every third a
  vkcube window for 50 s, every fourth `vkswap` FIFO for 5 s (every frame
  checked), every sixth `vksparse`. 126 cycles, 6.57 million GPU jobs, no
  fault, timeout or firmware crash, no `apple_agx` line but the table
  pool's growth (to 3 chunks); vkagx 127 runs, vkswap 31 (60.0 to 60.2
  frames/s, all frames whole), vksparse 21, vkcube 43: no failure. Scroll
  bursts of the five pages: 103 at 58.0 to 60.7 frames/s (the two others
  3 s after a reload of the Aquarium, before its first frame), longest gap
  40.1 ms. GPU objects 478 at the start, 310 at the end. One team ended in
  the debugger as it exited ("looper must be locked before proceeding";
  by the timing vkcube finishing its frames; not reproduced in 44 more
  exits: airos-works/haiku#291).

Build the tests: `tools/apple-silicon/vulkan/build.sh <sysroot> <out>`
(the GL sysroot of airos-ci's `deps/build-gl.sh`, the host's
wayland-scanner in PATH); vkagx and vksparse also build on Fedora.
`LD_PRELOAD=segvtrace.so` prints where a program crashed (arm64 has no
Debugger).

### Vulkan follow-ups (2026-12-05, branch `vk-followups`)

airos-works/mesa `airos-25.3.6-asahi` 2af82c81 to 30545d33,
airos-works/wayland-server `vk-followups` 3a01ecf to 9fbfb8c, airos-ci
branch `m1-vk-followups` (the pins and vkcube's patch). Nothing in the
Haiku tree changes but this page, vkswap's `VKSWAP_PATTERN` and the lab's
`wltest`.

- **A lost GPU is VK_ERROR_DEVICE_LOST** (airos-works/haiku#332):
  honeykrisp's `queue_submit_single()` returns it for a submission
  `apple_agx` refuses (it asserted), and the queue and device are lost
  from then on; a wait that `apple_agx` fails (ECANCELED, ENODEV, EIO) sets
  the device lost too (`vk_drm_syncobj.c`, it was VK_ERROR_UNKNOWN); no
  queue from the kernel fails `vkCreateDevice()` with it. vkcube (a
  release build: no asserts, its frame loop went on with the error) prints
  `vkcube: VK_ERROR_DEVICE_LOST: the GPU is lost` and exits with 1
  (airos-ci's Vulkan-Tools patch).
- **Exits** (#291): the in-process server's loopers kept dispatching while
  `exit()` destroyed libbe's statics under them. The server now holds its
  own looper, its windows and its application locked from an `atexit()`
  hook on (which runs before libbe's destructors). On an x86_64 QEMU (CI
  image of 2026-12-04; `wltest exit 3 dc`: a window, three frames, its
  destroy requests queued, `wl_display_disconnect()` with the arm64
  libwayland's disconnect call, `exit()`): the old server ended in the
  debugger in 89 of 100 exits ("looper must be locked before proceeding"),
  the new one in 0 of 400; without the disconnect 51 of 100 against 0 of
  800. A libbe change alone (BLooper dispatching nothing when it cannot
  lock itself) still gave 89 of 100: the window threads' path is the
  server's (`WaylandEnv`), so libbe is unchanged. A request sent after
  the freeze (a roundtrip from an exit handler) fails at once (EPIPE, -1
  after 20 us) instead of waiting forever. `tools/apple-silicon/vulkan/wltest`
  and `wlexitloop.sh` are the test.
- **No processor copy into wl_shm** (#289): the server offers
  `haiku_shm_area_v1`, wl_shm pools over areas of the client's team; the
  WSI hands the buffer the GPU blits each frame into (honeykrisp's mapping
  of it is an area) to the server as it is (`WSI_WL_BUFFER_HAIKU_AREA`).
  The server's clone is named "wl_shm", as vkswap expects.
- **Into the screen** (#289): toplevels are `BDirectWindow`s
  (`B_DIRECT_DEVICE_PIXELS`) where `/dev/graphics/apple_agx/0` exists
  (`HAIWAY_DIRECT_WINDOWS=0|1` overrides). At each present the WSI asks
  the server where the frame may go (`haiku_wl_direct.h`: the surface's
  view on the screen, clipped, up to 64 rectangles) and adds one compute
  dispatch to the present's submission, after the blit, that copies the
  blit's buffer into the frame buffer object (`APPLE_AGX_HAIKU_NR_FRAME_BUFFER`,
  as GL's direct present) in the frame buffer's format, enlarged at 200 %
  (nearest) or filtered at fractional scales; the server does not draw
  that commit again and marks app_server's copy of the screen stale there.
  `MESA_VK_WSI_HAIKU_DIRECT=0` turns it off; `MESA_VK_WSI_HAIKU_DIRECT_TRACE=1`
  and `HAIWAY_DIRECT_TRACE=1` say what happens. The server's side was
  tried on the x86_64 QEMU (`wltest direct 150 cover`, the API driven by a
  test client without a GPU): attached, 149 of 150 frames given a target
  (the first before the window was connected), one rectangle at the
  window's place, two while a native window covered half of it, one again
  after; frame callbacks every frame.

**What was seen on the Mac** (2026-12-05, natively from the SSD, the full
image of `vk-followups` on master 4d0d737728 with airos-ci's staging of
these pins; desktop at 200 %; `run/agx/vk/followups/` in the lab tree):

- **Regressions:** `agxgl tri` d1d71333, `scene 300 1024 768` 96777c2b,
  `300 256 256` 44ed3450, `120 1024 768` 6a5e173a; vkagx 82bf1ade,
  0662c506 (4x MSAA), cb93876b (4480x2520), e19c020e (256x256); vksparse
  PASS; vulkaninfo "Apple M1 (G13G B1)", Mesa git-106bfdbadd;
  `vulkan_backend_test` 204 passed, 0 failed; avd_decode PASS on four
  H.264 vectors (600 of 600 pictures at 2160p), bbb1080 at 459 pictures/s;
  GLTeapot 2,494 frames/s at its size, about 1,150 at 1024x768 (1,366 on
  2026-12-03 through the trial directory's Mesa); Summit's WebGL Aquarium
  at 60.0 frames/s (p95 gap 17.3 ms), also with vkcube drawing into the
  screen next to it.
- **Into the screen:** vkcube 598 of 600 frames into the screen (the first
  two before the window was connected). `VKSWAP_PATTERN=1` (a fixed picture
  every frame) compared with screenshots pixel by pixel: equal (within 1
  of 255 per channel, the 10-bit round trip) at 200 % at three places of
  the window after moves, equal outside a StyledEdit window put over it
  and nothing of the picture over that window, equal at 150 % (the
  filtered path) where the screenshot was not covered.
- **Processor time a frame** (`vkswap` FIFO, frames all whole; the
  program's presenting thread / app_server's whole team):

  | | into the screen | wl_shm from the blit's buffer (`MESA_VK_WSI_HAIKU_DIRECT=0`) | copied as before (`MESA_VK_WSI_DEBUG=noshm`) |
  | --- | --- | --- | --- |
  | 1024x768 | 0.53 / 0.04 ms | 0.27 / 9.5 ms | 0.43 / 9.6 ms |
  | 1920x1080 | 0.55 / 0.05 ms | | 0.57 / 17.2 ms |
  | 2240x1260 | 0.52 / 0.04 ms | 0.24 / 17.3 ms | 0.67 / 17.7 ms |

  app_server spent a whole core (17 ms of each 16.7 ms frame) drawing the
  larger windows at 200 %; into the screen it spends nothing. The
  presenting thread's extra 0.25 ms into the screen is kernel time while it
  waits for the copy (the present's wait grows from 0.15 to 0.7 ms): the
  unexplained kernel time of waits noted for GL ("Into the screen"); the
  blit and the copy are one GPU job (2 jobs a frame either way). Mailbox:
  665 frames/s into the screen at 1024x768 (every frame copied into the
  screen, as GL's direct present does), 2,406 with the wl_shm path
  (app_server then draws one in about 40 of them).
- **#291:** vkcube exits (`--c 100`, 190 of them over the run) without a
  debugger call; `wltest exit 3 dc` 0 of 400 (the server of 2026-12-04:
  97 of 100). The first version of the freeze made it worse on the Mac (1
  to 5 of 10 vkcube exits: "bogus pointer (double free?)" and segment
  violations in `BBlockCache` from `~BLooper()`): a direct window's
  destructor waits for app_server to stop its connection, the window was
  still quitting when libbe's statics went. The freeze now waits for
  windows that are quitting.
- **#332:** `agx_tool inject timeout` into vkcube: "vkcube:
  VK_ERROR_DEVICE_LOST: the GPU is lost", exit status 1, no debugger;
  into vkagx: its `vkWaitForFences()` returned -4 (VK_ERROR_DEVICE_LOST;
  -13 before), it exited; a firmware crash injected into vkcube: the same
  message and exit, after which vkagx and vulkaninfo find no GPU
  (VK_ERROR_INITIALIZATION_FAILED) instead of aborting.
- **Found and fixed on the way:** the server sent `wl_pointer.frame` to
  clients of `wl_seat` version 1; vkcube aborted ("listener function for
  opcode 5 of wl_pointer is NULL") whenever the pointer entered its window.

Not tried: a workspace switch while presenting, a resize of vkcube's
window by hand. The tests are built by `tools/apple-silicon/vulkan/build.sh`.

### Not done, and how

1. **The firmware log channel** delivered no message in any boot, not
   with work either (1,000 renders, timeouts and their recovery, a
   crash): it is silent at its levels as Linux' is.
2. **Presentation into the screen**: the present's submission waits in
   the kernel for its input fences (the frame's render): Summit's
   compositing thread waits 0.6 to 0.75 ms a frame there; a submission
   queued behind its input fences (the driver's thread sending it on when
   they signal) would not. Not started. The app_server's copy of the
   screen is written by the processor for Summit (a whole page about 4 ms
   on the helper thread); a back buffer of 16 KiB pages would let the GPU
   write it. The program's "unexplained kernel time while it waits"
   (0.8 ms a frame at the whole screen) was the firmware heap's first fit
   search, fixed on 2026-12-05 ("Where a frame's time went", below).
3. **The GPU after a firmware crash** stays lost until the Mac restarts;
   starting Apple's firmware again without a reset was not tried (Linux
   does not either). Programs that were drawing go on without it, but
   only a program started anew draws again (with softpipe); Summit keeps
   trying to make GPU contexts (airos-works/summit#356). The watchdog
   (no job finished for 30 s) was not provoked; a GPU fault event (as
   opposed to a timeout event that carries a fault) was never seen, also
   with hard faults: its path is the timeout's.
4. **User time stamps** are copied when the job is done: a query read
   before (Mesa waits for the batch first) would see the old value. Their
   objects are allocated per command in the firmware's window (64 MiB);
   nothing checks that window's use under many contexts.
5. **Vulkan windows** go into the screen by the GPU since the follow-ups
   (#289, above); a window the window system draws (covered by more than
   64 rectangles, moving, the screen blanker) is still drawn by app_server
   from the blit's buffer, without the WSI's copy. The present's 0.25 ms
   of kernel time a frame was the heap's search (fixed 2026-12-05, below).
   Buffers and sync objects
   cannot be shared between processes or APIs (no PRIME, no sync files):
   the extensions for it were hidden until #290 (below). x86_64's
   Wayland programs keep the exit race the arm64 libwayland fixed
   (airos-works/haiku#288).
6. **Vulkan's conformance tests** (dEQP-VK) were not run; what was run is
   the lab's three programs, vulkaninfo and vkcube. A Wayland program's
   exit ended in the debugger once in 43 vkcube runs (#291, fixed by the
   follow-ups). Queues of high or
   real-time priority are refused by Mesa itself, as on Linux without
   privileges.

### Assumed, not verified

1. The firmware's register ranges (`kT8103IOMappings`) are the Rust
   driver's for the T8103; the log shows Linux' addresses one for one.
2. Shared memory is ordinary cached memory for the CPU (as Linux has it:
   `map_wc: false`), user buffers too, also those Mesa asks to be
   write-combined (the GPU is coherent with the CPU's caches); "private"
   objects are cached by the firmware: their frees wait for a cache flush
   (`DestroyContext` without or with a context), which the 1,000-render
   runs exercise every 64 renders and at every tear-down, Mesa's jobs
   every 64 retired jobs when the GPU is idle, every 1,024 freed objects
   otherwise, and at every close of the device.
3. The UAT's TLB is not invalidated after the kernel half's first
   mappings (nothing was mapped there before); a user VM's slot is
   invalidated with `tlbi aside1os` when it is bound and unbound, as
   Linux does, and after unmaps from a bound VM (the whole ASID, where
   Linux invalidates the range).
4. A buffer whose handle is closed while jobs of its file are in flight
   is unmapped at once (as Linux does) and its memory freed when they are
   done; Mesa frees buffers only after their last use anyway.

### Sharing buffers and sync objects (#290, 2026-12-05, branch `agx-sharing`)

Buffers, sync objects and sync files as file descriptors (Linux' PRIME,
syncobj descriptors and sync files): ABI 3 of `apple_agx_haiku.h`. With
them honeykrisp has `VK_KHR_external_memory_fd`, `_semaphore_fd`,
`_fence_fd`, `VK_EXT_external_memory_dma_buf`,
`VK_EXT_image_drm_format_modifier`, `VK_EXT_queue_family_foreign` and
`VK_EXT_physical_device_drm`, and the asahi GL driver
`GL_EXT_memory_object_fd` and `GL_EXT_semaphore_fd`, native fence file
descriptors and the dma-buf implicit sync of shared buffers.

**The design.** The first plan (in #290) was a token scheme: re-open the
device, bind that open to an exported object, import with a one-time
secret only the holder of the open can ask for. The tree has something
better: a driver can make a file descriptor of its own (`alloc_fd()` with
its `fd_ops`, `fd_hold_module()`, `new_fd_user()`; mali_csf's sync
files were the first), which the kernel passes on as any other (`dup()`,
`fork()`, a unix socket's `SCM_RIGHTS`). `agx_share.cpp` makes three kinds:
a buffer (dma-buf: `lseek(SEEK_END)` is its size, as Mesa reads it;
`fstat()`'s `st_ino` names the buffer; `poll()`; dma-buf.h's
`EXPORT_SYNC_FILE`/`IMPORT_SYNC_FILE`), a sync object, a sync file
(`poll()`, `SYNC_IOC_MERGE`, `SYNC_IOC_FILE_INFO`). The FD_TO_HANDLE
requests look the number up in the caller's own table (`get_fd()`) and
take it only if its `fd_ops` are the driver's.

Security: the descriptor is the capability, as on Linux. A team that was
never given it (by its exporter, through inheritance or a socket) cannot
name the buffer: there is no global name, token or secret to guess, leak
or replay; a number that is free, or another kind of descriptor (a pipe,
the device's own, a sync file where a buffer is asked for) is refused
(EBADF, EINVAL). Buffer handles stay per open. A buffer's memory is a
kernel area without `B_CLONEABLE_AREA` (no team can clone it by its id)
and its clones in teams (`APPLE_AGX_HAIKU_NR_MAP_BO`) are not cloneable
either, so CPU access also goes only through a handle of the caller's
open. VM-private buffers and the frame buffer are not exported (EINVAL).

Lifetimes: buffers and sync objects are referenced by every open that has
a handle, every mapping and every descriptor. Jobs use a buffer through
their file's VMs only, and files' jobs end in no common order, so a
*shared* buffer's reference of an open with jobs in flight is let go of
only when those jobs are done (`agx_sync.h`, `buffer_release()`; the
export itself drops such a reference, for jobs submitted before it); the
last reference, whoever drops it, then frees memory no job can use. A
buffer never shared keeps the old rule (its memory freed after its file's
jobs). Fences can be composites (a merged sync file, a reservation): one
level deep, per queue only the latest fence (a queue's jobs end in
order), at most 256. The reservation (implicit sync) holds only what
user land imports: the kernel adds no fences of its own, Mesa's asahi
drivers synchronize explicitly (as on Linux). `poll()` and `select()`
waiters are woken where jobs retire.

`agx_sync.cpp` (fences, merges, sync objects, reservations, the
reference rule) has no kernel calls; `src/add-ons/kernel/drivers/graphics/
apple_agx/test/run.sh sync` runs `sync_test.cpp` on the build host under
ASan/UBSan, including both orders in which two files' jobs can end.

**Mesa** (airos-works/mesa `airos-25.3.6-asahi` 3a8c97b5): the libdrm
stand-in has PRIME and the syncobj descriptor calls as libdrm's (0 or -1
with errno); requests of other types than DRM's (dma-buf, sync_file) go
to the descriptor unchanged (the driver matches type and number, so the
BSD encoding Mesa's Haiku build uses works); `haiku_agx_has_prime()`
(`DRM_CAP_PRIME`) turns the extensions on, so a kernel before ABI 3 gets
none of them and the GL driver its old in-process paths. honeykrisp does
not compress images in memory that leaves the device on Haiku (the GL
driver cannot know their usage); `agx_resource_from_memobj()` lays out
GL's textures in such memory as honeykrisp does (linear for
`GL_LINEAR_TILING_EXT`, else GPU-tiled). GL semaphores signal through
`fence_server_signal()` (the work goes out, the context's last fence goes
into the semaphore's sync object); a transfer that maps memory for the
processor waits for the server-side waits still queued and for a shared
buffer's reservation first.

**Tests** (`tools/apple-silicon/share/build.sh SYSROOT OUT`):

	agxshare            # ioctls alone: buffers, teams (SCM_RIGHTS), security,
	                    # sync objects, sync files, a killed team, 20,000 rounds
	vkshare [rounds]    # two processes: images (optimal, linear, DRM modifier),
	                    # semaphores (OPAQUE_FD, SYNC_FD), fences (SYNC_FD, poll())
	glvkshare [rounds]  # GL ES and Vulkan on one image: memory objects, semaphores

Every one compares the driver's counts (buffers, sync objects, object
descriptors, shared buffers: `apple_agx_haiku_stats`) before and after.
Lab image of this branch: `m1imac/build-share/airos-apple.image`
(inputs `m1imac/image-inputs-share`: the image-inputs-vk3 set with this
Mesa's two libraries).

**What was seen on the Mac** (2026-12-05, natively from the SSD, the full
image of `agx-sharing` on master 7fcc837f46 with these two Mesa libraries;
desktop at 200 %; `run/agx/share/` in the lab tree):

- `agxshare`: all passed; 20,000 export/import/close rounds at 10.3 us
  each, the driver's counts back where they were.
- `vkshare 30` and `vkshare 200`: all three kinds passed in every round,
  6.2 ms a round; the parent's `poll()` of the child's fence (a sync file
  of GPU work still running) waited 0.1 ms a round. The same with vkcube
  drawing into the screen beside it. `glvkshare 20` and `100`: passed
  (the device UUIDs equal).
- A `vkshare 3000` killed (`kill -9`) mid-run, once the child, once the
  parent: the other side failed or ended, and afterwards the driver's
  counts were the baseline's (object descriptors 0, shared buffers 0,
  buffers and sync objects as before), nothing in the syslog.
- vulkaninfo lists the seven extensions; `VkPhysicalDeviceDrmPropertiesEXT`
  has a render node 0:181 (the device's `st_rdev`).
- **Regressions:** `agxgl tri` d1d71333, `scene 300 1024 768` 96777c2b,
  `300 256 256` 44ed3450, `120 1024 768` 6a5e173a; vkagx 82bf1ade,
  0662c506, cb93876b, e19c020e; vksparse PASS; `vulkan_backend_test` 204
  passed; avd_decode 113 passed (2 unsupported, as before); GLTeapot 2,500
  frames/s at its size; vkcube 298 of 300 frames into the screen;
  Summit's WebGL Aquarium (500 fish) 60.0 frames/s, p95 gap 17.9 ms.
- Again on the image of the branch merged with master e6f8efe45a (#294,
  the CPU counters) and Mesa built at 3a8c97b5: agxshare, `vkshare 100`,
  `glvkshare 50` passed, the counts at zero afterwards; the same hashes,
  vksparse, `vulkan_backend_test` 204, avd_decode 113; vkcube 298 of 300
  into the screen; GLTeapot 2,517 frames/s; the Aquarium 60.0 (p95 17.1
  ms). The Mac was left on that image, installed afresh.

Not done: dEQP-VK `api.external.*` (no dEQP for Haiku: its platform layer
is not ported); EGL's dma-buf images (the Haiku EGL platform has no
EGLImage); timeline export/import of sync files by point (the kernel takes
`DRM_SYNCOBJ_*_FLAGS_TIMELINE` with Linux' newer `point`, Mesa's header
has none yet).

### Where a frame's time went (2026-12-05)

GLTeapot at 1024x768 showed about 1,150 frames/s on the Mac where 1,366
had been seen on 2026-12-03 through the trial directory's Mesa. **Not a
regression**: GLTeapot renders at the frame buffer's density
(`BGL_DEVICE_PIXELS`, its commit 8feea94adb with libglvnd's
`HAIKU_DIRECT_DEVICE_PIXELS`), so its 1024x768 view is a 2048x1536 frame,
four times the pixels of the frame of 12-03 that the present's copy
enlarged. `HAIKU_EGL_STATS` names the frame's size: "592x538" and
"2048x1536" now, "296x269" and "1024x768" then. At the same frame size it
is faster than on 12-03: a 512x384 view (a 1024x768 frame) 2,370 frames/s
(12-03: 1,366, with the enlarging copy), and `glviewbench`, which renders
at the view's size, as on 12-03 (1,276 frames/s at 1024x768 against
1,307; 2,966 at 296x269 against 2,973). Neither Mesa 3a8c97b5 nor the
app_server (0.00 ms a frame) changed anything.

**Where the time went**: per thread times (`get_thread_info()` before and
after 4 s) gave GLTeapot's drawing thread 0.16 ms of kernel time a frame
at its own size (40 % of the thread), `strace` two submissions a frame of
44 us (the render) and 78 us (the present's copy), and `profile -a -k`
`agx::GpuHeap::Allocate()` as the kernel's one large item: the firmware
structures of every command come from the driver's heaps, whose search
was first fit, a bit at a time, from the first block's start. The
firmware caches the "private" heap: what is freed there waits on a
garbage list for the next cache flush (every 64 retired jobs with the GPU
idle, every 1,024 freed objects otherwise). The busier the GPU, the more
garbage and objects in flight lay before the first free unit, so every
allocation walked over thousands of units in use: that was the
"unexplained kernel time while waiting" (0.8 ms a frame at the whole
screen, 0.25 ms in Vulkan's present, 0.6 to 0.75 ms in Summit's present).
The heap now searches on from where the last object was cut (next fit:
objects are freed in about the order they were made) and skips whole
words of the bitmap (`GpuHeap::_FindFree()`, checked against a plain
search on 2 million random bitmaps on the build host).

| | before | after |
| --- | --- | --- |
| GLTeapot, its own size (592x538 frames) | 2,504 frames/s; thread 0.24 user + 0.16 kernel ms a frame | 3,530 frames/s; 0.24 + 0.024 ms |
| GLTeapot, 1024x768 view (2048x1536 frames, GPU-bound) | 1,077 to 1,119 | 1,056 to 1,082 (fence wait 0.47 ms) |
| `glviewbench` 296x269 / 1024x768 / whole screen: frames/s, ms of the program a frame | 2,966 / 1,276 / (12-03: 440, 1.05 ms); 0.24 / 0.40 | 4,888 / 1,384 / 470; 0.11 / 0.31 / 0.33 |
| `vkswap` 1024x768 into the screen, FIFO: presenting thread a frame | 0.53 ms (follow-ups) | 0.28 ms |
| `vkswap` mailbox 1024x768 | 665 frames/s, 0.49 ms | 773 frames/s, 0.18 ms |
| Summit, WebGL Aquarium (500 fish): the present's dispatch | 0.6 to 0.75 ms (12-03) | 0.05 ms; 60.0 frames/s, p95 gap 17.4 ms |

The rest of the difference between a waiting and a busy program is the
clock, not the kernel: `pmcstat -t` of GLTeapot's thread counts the same
1.46 million instructions and 0.74 million cycles a frame at both sizes,
but at the larger size the thread waits half of each frame for the GPU,
and the performance cluster then runs at about 1.6 GHz instead of 2.84
(cpufreq follows the load), so the same cycles take longer. A test
program that works 250 us and sleeps 500 us shows the same (0.67 GHz;
3 to 11 us of kernel time a wait).

Regressions after the change (lab tree `run/agx/perf/`): `agxgl tri`
d1d71333 (0.40 ms a run, 0.45 before), `scene` 96777c2b, 44ed3450,
6a5e173a; vkagx 82bf1ade, 0662c506, cb93876b, e19c020e; vksparse PASS;
`vulkan_backend_test` 204 passed.

## The Neural Kit on the GPU (2026-12-04)

The Neural Kit's Vulkan back end (`vulkan.neural`) on honeykrisp: the
"V0" milestone of the Neural Engine study (`m1imac/state/ane-plan.md`).
What was measured, model by model, is in `docs/airos/NEURAL-KIT.md`
("Apple M1 iMac"); this is how, and what else was seen.

	m1imac/state/neural/push.sh       # models, speech model, recordings, tests, avd clips
	m1imac/state/neural/push-dev.sh   # libneural, vulkan.neural, neural, tests of build-airos-hw
	                                  # into ~/config/non-packaged (they shadow the packaged ones)
	m1imac/state/neural/nk-soak.sh    # the soak, run on the Mac (sh nk-soak.sh <minutes>)

Under ssh `LIBRARY_PATH` is empty, so a non-packaged `libneural.so` is not
found: `export LIBRARY_PATH=/boot/home/config/non-packaged/lib:/boot/system/non-packaged/lib:/boot/system/lib`.
The models come from `/mnt/HaikuWork/tmp/neural` (`fetch-models.sh`'s set,
Whisper tiny.en converted by `whisper_convert.py`).

**Results** (natively from the SSD, image of apple-hwtest 07802f2aca and
3001483d2c with Mesa 8c033ead):

- `neural devices`: `vulkan/0` "Apple M1 (G13G B1)" (Honeykrisp, Vulkan
  1.4.328), the default for float networks. `vulkan_backend_test` passed
  149 of 149 before any change.
- GPU against the eight CPU threads: MobileNet V2 4.3 / 7.6 ms,
  EfficientNet-Lite0 5.1 / 10.2, DeepLab V3 8.8 / 13.3, Whisper's encoder
  100 / 300 ms (all agree with the CPU); BlazeFace and quantized models
  stay on the CPU, and so does Whisper's decoder (17.9 / 3.8 ms a token on
  the GPU / CPU: airos-works/haiku#333).
- Speech: a 30 s window 0.24 s (encoder on the GPU) against 0.44 s on the
  CPU; Lookout 200 runs a second on a picture, 30 a second from the
  built-in camera, on the GPU.
- Nothing regressed: `agxgl` `tri` d1d71333, `scene 300 256 256`
  44ed3450, `scene 120 1024 768` 6a5e173a; `vkagx` 82bf1ade; GLTeapot
  2,482 frames/s; vkcube 600 frames; `avd_decode` of
  h264-ibp-1920x1080 30 of 30 pictures equal to FFmpeg's.

**Two problems found**:

1. **A native hang under process churn** (airos-works/haiku#334, fixed in
   apple-hwtest 1c7d0e4536): short multi-threaded processes that read a
   file mapping and exit with threads blocked hung the Mac within
   minutes, natively only; CPUs stopped taking interrupts. Not the
   GPU's: the reproducer (`state/neural/stress/thrash.c`) uses none.
   **Cause**: the kernel and its add-ons did every atomic operation with
   load/store-exclusive loops (libgcc's outline atomics, whose LSE flag
   only user land set). At EL2 on the M1 those lost a spinlock's release:
   woken waiters of the thrash process's user mutex spun for ever, with
   interrupts off, in `ConditionVariableEntry::_RemoveFromVariable()`'s
   try-acquire loop on the condition variable's lock, whose value was
   the tag that very loop swaps in, while none of them had taken it. Now
   the kernel and its add-ons use the LSE instructions where the CPU has
   them (as macOS and Linux do). See "Finding a CPU that takes no
   interrupts" below for how it was found without a console.
2. **The GPU lost once** (airos-works/haiku#332): one job of the back
   end's tuning (a single compute dispatch) never finished; after 30 s
   `apple_agx`'s watchdog declared the GPU lost until restart and
   honeykrisp aborted the program in its next submit. Not seen again in
   any of the runs after.

**Soak** (as a hypervisor guest, `nk-soak.sh 30`): 30 cycles of a minute (guest time, which ran at about
half the wall clock's pace: 31 minutes of guest time, about an hour of
wall time) with GLTeapot, a vkcube window, a `neural run` of MobileNet V2
on `vulkan/0` and one of Whisper's encoder on `vulkan/0` running all
along, and every cycle `agxgl scene 120 1024 768` (6a5e173a every time),
`vkagx` (82bf1ade every time), `avd_decode` of h264-ibp-1920x1080 (30 of
30 pictures equal to FFmpeg's every time) and `neural compare` of
MobileNet V2 on the GPU against the CPU (agree every time); every fifth
cycle a transcription of the Kennedy recording with the default choice
(the text right 6 of 6 times). No fault, timeout or lost GPU, no crash;
the long-running programs were all alive at the end. With the encoder
running all along, MobileNet V2 on the GPU took 25 to 98 ms a run (the
GPU runs one job at a time: a small network waits behind a 100 ms one)
against 14 to 20 ms on the busy CPU. The log is `m1imac/run/neural/soak-guest-30min.txt`.
Natively the same soak hung within its first minute (#334); with the fix
it ran natively for 30 minutes (apple-hwtest 1c7d0e4536): 30 of 30
cycles with every check passed (`agxgl` 6a5e173a, `vkagx` 82bf1ade,
`avd_decode` 30 of 30, `neural compare` agreeing, the Kennedy text right 6
of 6 times), the long-running programs alive throughout, MobileNet V2 on
the GPU 17 to 73 ms a run beside the encoder. The log is
`m1imac/run/neural/soak-native-30min.txt`.

### Finding a CPU that takes no interrupts (#334)

A native run has no console, memory does not survive a restart (iBoot
clears it: a pattern written from m1n1's proxy was gone after a watchdog
reset) and the cores' CoreSight debug registers (`coresight-reg` in the
ADT) answer reads from another core with SErrors: no PC from outside. What
worked is in the branch `i334-diag` (not for merging):

- **A per-CPU record ring** of the last exceptions (ELR, ESR, FAR, SPSR,
  time), context switches and breadcrumbs (`arm64_breadcrumb()`) at the
  points to bisect; another CPU prints it.
- **Two watch threads**, on CPU 0 and on the last CPU, that send every
  other CPU an ICI that does nothing every 100 ms and report one whose
  mailbox stays full for a second. One watch alone was not enough: the
  stuck CPU could be its own.
- **A dump straight to the disk**: the report goes to 4 GiB into the
  airOS partition, past BFS, through a polled write of `apple_nvme`
  (no syslog daemon, no I/O scheduler, no condition variable), and is
  read back from Fedora (`dd` of `/dev/disk/by-partlabel/airOS`,
  `state/i334/readdump.sh`). The stuck thread's page tables, its stack
  (only mapped pages: `QueryInterrupt()`) and the condition variable it
  waits on (lock value, entries) go with it.
- **The SoC watchdog as a probe**: the watches pet it; after a dump the
  timeout says how far the dump got. A Mac that resets by itself also
  needs no plug cycle, and comes back in Fedora, where the dump is read.
- **Spinlock holder tags**: a taken spinlock's value is the low bits of
  the address that took it, so a lock held by nobody shows who wrote it
  last.

`state/i334/run.sh` starts the reproducer and watches the Mac by ping;
`again.sh` boots the install again and runs it once more.

## The video decoder

The M1's video decoder ("AVD", `apple,t8103-avd`) is a Cortex-M3 in front
of fixed-function pipes for H.264, HEVC and VP9. Apple's driver loads a
firmware into the Cortex-M3 that turns a "frame parameters" structure into
instruction words for the pipes. air/OS loads none of Apple's: the
words are built by the program that decodes (`src/add-ons/media/plugins/
apple_avd`, after Eileen Yoon's MIT model of the decoder, github.com/eiln/avd)
and the driver writes them into the H.264 pipe's instruction register,
starts the post-processing pipe and waits until the picture is through.
The wait is an interrupt since #293: the Cortex-M3 runs a firmware of ours,
`apple_avd/cm3/avd_cm3.S` (Asahi's MIT avd-fw written out in assembly, 996
bytes, built by `cm3/build.sh` with LLVM 18's `llvm-mc`/`ld.lld` into the
header the driver compiles in), which only turns the pipes' interrupts
into mailbox words; the mailbox's interrupt (AIC 541) wakes the decode.
`interrupts false` in the driver's settings polls the status register as
before. The design study, the register facts and their
licences are in `m1imac/state/avd-plan.md`.

- `src/add-ons/kernel/drivers/video/apple_avd`: `/dev/video/apple_avd/0`
  (`headers/private/drivers/apple_avd.h`). Powers `avd_sys` from the first
  `open()` to the last `close()` (a power cycle of the domain is the block's
  reset, its DART included), sets up the DART with translation, writes
  the tunables (Asahi's MIT `avd-fw`, `tunables_v2.h`), hands out buffers
  (16 KiB runs, `apple_agx`'s allocator) mapped into the caller and into
  the DART, and decodes one picture at a time. Several programs may have it
  open (MediaPlayer opens a file twice), up to 16 file descriptors: each
  has an **address space of its own** in the DART (its buffers and an
  instruction FIFO, nothing else), which the driver selects (TTBR of the
  stream, TLB flush) before each of its pictures, so the device addresses
  in one program's words reach its own memory or fault, never another's
  (#295). The words go into the pipe's instruction queue only as fast as
  it has room (120 entries; #292). A picture that is not through in 200 ms
  resets the block: the power cycle keeps the DART's tables in memory, the
  registers are set up again, every buffer stays where it was.
- `src/add-ons/media/plugins/apple_avd`: `AvdEngine` (buffer layout and
  instruction words; `AvdHevc.cpp` and `AvdVp9.cpp` those of HEVC and
  VP9), `AvdDecoder` (sunxi_cedar's picture handling and its H.264, HEVC
  and VP9 parsers), `AvdPlugin` (the Media Kit add-on `00_apple_avd`,
  sunxi_cedar's: H.264, HEVC and VP9 registered only where the device
  exists; the FFmpeg add-on for fields, more than ten bits, 4:4:4, VP9
  profiles 1 and 3 and pictures under 64x64, and when
  `APPLE_AVD_SOFTWARE` is set in the environment).
- `src/bin/avd_decode`: the test. `avd_decode -c ref.framemd5 f.264` decodes
  an Annex B file and checks FFmpeg's framemd5 of NV12 pictures (`ffmpeg -i
  f.264 -pix_fmt nv12 -f framemd5 ref.framemd5`; ten bits as P010, H.264
  4:2:2 as NV16 and P210); `f.ivf` (VP9) is checked against libvpx's
  per-frame MD5s (I420, 16 bit samples for ten bits: the test vectors'
  `.md5` files, or FFmpeg's framemd5 of `yuv420p`/`yuv420p10le`); `-f`
  prints the instruction words without the device (also on a Linux host);
  `-m rgb32|422|nv12|i420|p010 file` decodes a file's video track through
  the Media Kit and prints the decoder, the rate and the processor time;
  `-I f.264` is the isolation test: a second team (the victim) allocates
  a buffer and this one decodes the first picture with words that write
  the output into it and read the slice from it, and tries `clone_area()`
  of it.
  `AVD_TEST_QP_MIN=n` and `AVD_TEST_PAD=n` change every picture's words
  (how #292 was narrowed down). The test hooks are compiled into
  `avd_decode` only (`AVD_TEST_HOOKS`), not into the add-on.

The driver and the add-on are in the `haiku` package, and the driver is
**on by default since 2026-12-04**; `enable false` in
`/boot/home/config/settings/kernel/drivers/apple_avd` switches it off, and
then there is no device, the add-on registers nothing and the FFmpeg
add-on decodes H.264 as before. `APPLE_LAB_AVD = 1 ;` in the build
directory's `UserBuildConfig` gives a lab image a settings file that only
states `enable true` and `avd_decode`. The Media Kit gives a format to
the add-on registered first; since 2026-12-04 it registers the add-ons
of a directory by name (`AddOnManager`), so the packaged `00_apple_avd`
comes before `ffmpeg` (packagefs lists a package's files in the
package's order, where `ffmpeg` came first and took H.264).

### Test steps

From m1n1's proxy, before any air/OS code (the rehearsal of 2026-12-04):

	lab.sh fresh; lab.sh sync
	scp job.json m1pi:m1/        # oracle.py output: eiln's words for a stream
	lab.sh py tools/avd_probe.py --adt --job job.json [-n N] [--init tunables]

`tools/pi/avd_probe.py` powers `avd_sys` (a power cycle first), sets up the
DART, writes m1n1's init sequence or only the tunables, writes each
picture's slice and words, polls the status register and prints the MD5
of the NV12 planes cropped to the picture. On air/OS:

	avd_decode -q -c f.nv12.framemd5 f.264        # PASS: n of n pictures match
	avd_decode -m rgb32 f.mkv                     # decoder "apple_avd", rate, processor
	APPLE_AVD_SOFTWARE=1 avd_decode -m rgb32 f.mkv   # the same in software
	tools/lab.sh alog apple_avd                    # open/close, timeouts, resets

The vectors are the Cubie work's (`/mnt/HaikuWork/cubie/evidence/video/
proto/vectors/h264-*.264`), the references made with the build server's
FFmpeg (`/data1/scratch/ihd/host/ffbuild/ffmpeg ... -pix_fmt nv12 -f
framemd5`); for streams with a left crop that is not a multiple of 32
FFmpeg needs `-flags unaligned` to crop as the standard says
(CVFC1_Sony_C).

### What was seen (2026-12-04, M1 iMac)

- **Proxy rehearsal:** with eiln's own instruction words, 1080p IBP, 320x240
  CAVLC B, 640x360 High and weighted B streams byte-exact with FFmpeg on
  the first try. Only the tunables are needed: m1n1's macOS-traced writes
  outside the decode block (+0x1000000, piodma, "wrap") and its DART
  values (+0x60/0x68/0x6c) make no difference. A pipe that was left
  waiting stays stuck until `avd_sys` is power-cycled. eiln's model hangs
  the pipe on PPS scaling lists without 8x8 lists (h264-cqm-640x360); the
  air/OS words send the full set.
- **Driver:** 112 of the 113 eight-bit 4:2:0 progressive H.264 vectors (113
  since the second round, below)
  byte-exact (conformance streams with CABAC, CAVLC, multiple slices,
  weighted prediction, long-term references, scaling lists, constrained
  intra prediction, cropping; x264 streams up to 2160p, open GOP).
  BASQP1_Sony_C (slice QP 0) times out at every picture (status 0x2846108);
  SP1/sp2 (SP slices) are refused. A 600-picture 2160p x264 High clip
  (30 Mbit/s) is byte-exact.
- **Pipe time** per picture: 1080p 2.0 ms, 2160p 8.3 ms; 320x240 0.1 ms.
- **Through the Media Kit** (`avd_decode -m`, decode-ahead thread, the
  M1's eight cores), processor time per picture, hardware against the
  FFmpeg add-on: 1080p B_RGB32 1.34 ms against 7.2 ms, I420 0.98 against
  7.2; 2160p B_RGB32 4.8 ms against 33 ms, I420 2.5 against 33. Rate: 1080p
  ~430 pictures/s both ways, 2160p 115 against 121 (the pipe's 8.3 ms
  limits; FFmpeg uses four cores for it).
- **MediaPlayer** plays 1080p and 2160p30 on the decoder (two decoders
  open at once). SMC system power (PSTR) while playing, idle 18.6 W:
  1080p 24.2 W hardware against 24.9 W software; 2160p 24.4 W against
  27.0 W. Most of the rest is app_server scaling the picture to the 4480
  wide panel in software (one core busy in both cases).
- **Concurrency and soak:** a 2160p decode, a conformance stream and a 1080p
  Media Kit decode at once, all complete and byte-exact. Soak: ten
  minutes of two programs decoding without a pause (2160p I420 and 1080p
  B_RGB32 through the Media Kit, 91 + 33 runs, about 54,600 2160p and
  59,500 1080p pictures): no timeout, no reset, no DART fault, free memory
  afterwards as before (`m1imac/run/avd/soak*`).

### What was seen, second round (2026-12-04, M1 iMac, full image, packaged)

- **Isolation (#295):** `avd_decode -I h264-ibp-1920x1080.264` against the
  driver of d1b3988a36: the attacker's output landed in the victim's
  buffer (3,130,091 of 3,133,440 bytes changed) and its slice read from
  the victim's buffer gave the picture byte-exact
  (`m1imac/run/avd/i295-before.txt`). With an address space per client:
  the DART faults ("no table for the address"), the victim's buffer is
  untouched, the read gives garbage after a reset, `clone_area()` of the
  victim's area is refused, and the victim's own decode afterwards is
  byte-exact (`i295-after.txt`).
- **The instruction queue (#292):** not QP 0. The H.264 VP's queue holds
  120 words (register 0x4018 + 4 * VP; its fill level at 0x402c + 4 * VP);
  a slice's words wait there until the slice before is decoded, and more
  than about 13 small slices in a picture overflowed it, which the pipe
  never finished (x264 streams with `slice-max-mbs`, QP 1 and 28 alike;
  raising BASQP1's QP to 26 did not help, padding a one-slice picture to
  470 words did not hurt). The driver writes only as many words as there
  is room for: BASQP1_Sony_C and x264 streams of 20, 33 and 39 slices a
  picture byte-exact, **113 of 113** eight-bit vectors. The pipe time of
  the 2160p clip is unchanged (8.26 ms).
- **Packaged:** with the add-on in the `haiku` package the Media Kit gave
  H.264 to FFmpeg (packagefs listed `ffmpeg` first); since the Media Kit
  registers a directory's add-ons by name, `avd_decode -m` and MediaPlayer
  get `apple_avd` from the packaged files, with no settings file and
  nothing in non-packaged.
- **A panic under GPU load**, found by the soak: with GLTeapot running and
  four programs decoding, the Mac went off the network after 1 s to 4
  minutes (natively: no console, the plug 21 to 37 W;
  `panic_reboot_timeout 10` in the kernel settings made it restart, so a
  panic). As a hypervisor guest (`lab.sh bundle --efi <loader>`, `lab.sh
  boot`: the SSD's install with a serial console) it showed `vm_page_fault:
  unhandled page fault in kernel space` in `AppleAVD::Sync()`: a `dc ivac`
  on the buffer's kernel area, a permission fault the arm64 VM does not
  resolve for cache maintenance (#296). It did not depend on the
  per-client address spaces (the same with one space for all). The driver
  now does its cache maintenance through the linear map; the same load ran
  15 minutes without it, before the soak below. The kernel's own fix (#296,
  master de09d57a67: a "dc ivac" abort is a write) was run on the Mac
  with the driver's workaround taken out again: its test driver passes
  (synthetic 7 of 7, hardware 3 of 3; the M1 has no hardware dirty bit,
  HAFDBS 0, so a clean page takes the abort and is resolved), and GLTeapot
  with four programs decoding ran 35 minutes without a panic (614,972
  pictures, `m1imac/run/i296/`). The workaround stays.
- **MediaPlayer:** 1080p30 plays without a dropped frame; 2160p30 plays,
  with 44 to 46 frames dropped in 30 s, as with the FFmpeg add-on (7 to 53
  in three runs): MediaPlayer converts to B_RGB32 and the app_server scales
  the 4K picture in software. **airTime** (1.0.0-41) plays 1080p30 and
  2160p30 on the decoder with none dropped, its threads at about 40 % of
  the processor time they take in software
  (`m1imac/run/avd/airtime-cpu.txt`).
- **Soak** (`m1imac/run/avd/tools/soak2.sh`, natively from the packaged
  driver and add-on, 2026-12-03 23:16 to 2026-12-04 00:07 UTC, 50 minutes,
  stopped there for an owner test): two GLTeapot windows on the GPU and, without a pause,
  a 2160p I420 and a 1080p B_RGB32 Media Kit decode, the conformance suite
  and the 2160p clip against its framemd5, with the isolation test every
  five minutes. 405 + 181 Media Kit runs all complete on `apple_avd`, 20
  suites all 113 of 113, 38 of 38 clip runs byte-exact, 11 of 11 isolation
  tests passed; the driver counted 898,628 pictures, 11 timeouts and 11
  resets (those of the isolation tests, on purpose), 23 waits for the
  instruction queue; free memory 15.22 GB before, 15.27 GB after. Before it,
  the same load without the isolation test for 15 minutes.
- **Restarts:** about ten boots of the image in this round (installs,
  setting changes, three panics before the fix), each with the driver
  loaded and decoding afterwards.
- **Sleep with decodes in progress** (2026-12-04,
  `m1imac/run/avd/tools/sleep-test3.sh`, `run/avd/sleep3-20261204.txt`):
  three sleeps (`systemsleep -t` 30, 90 and 300 s; entry about 0.6 s, exit
  0.31 s) while a 2160p H.264 clip and a 1080p conformance stream are
  decoded and checked against FFmpeg's framemd5 without a pause, and a
  1080p Media Kit decode: 4 of 4 and 213 of 213 runs byte-exact (runs
  across every sleep, and runs started after each wake), 39 of 39 Media
  Kit runs complete; 79,068 pictures, no timeout, no reset, no DART
  fault.

### HEVC (branch `avd-hevc`, 2026-12-04)

HEVC Main (eight bits, 4:2:0) goes the same way as H.264: the words are
built in user land and written into the HEVC pipe's slot (VP 0, 0x4004;
"done" 0x4, "error" 0x2 in the status register), no firmware.

- `AvdHevc.cpp` (part of `AvdEngine`): a picture's words are made when all
  its slice segments are in (the first segment's words depend on the
  later ones: avid's "tiles in a later segment"). Header, line buffers,
  references, scaling lists and the slice segment loop (entropy, CTB and
  motion vector windows, tiles, entry points) after eiln's MIT
  `avid/h265/halv3.py`; where her model is known to fail conformance
  streams, the Asahi Linux driver's facts: the block size and PCM fields,
  bit 16 of the deblocking word, the header's TMVP bit (SPS flag, not
  IDR), the co-located picture at `collocated_ref_idx` and only if it has
  motion vectors (a picture decoded as intra keeps none), explicit
  weights only where they are not the defaults, all scaling lists always
  (size word 0x127ffff), the line buffer sizes, the post-processing pipe
  started once a tile.
- The driver's decode ioctl takes the HEVC pipe and `submits`: the start
  word goes to 0x4014 once and one plain exec word more for each further
  tile (m1n1's MIT `fw/avd` writes them all before polling); a caller
  with the shorter structure of the first driver gets one.
- `AVD_HEVC_VARIANT` (only `avd_decode` and its host build read it), a
  sum: 1 avid's deblocking bit 16 (strong intra smoothing), 2 avid's
  TMVP bit (the first slice's flag, not for IDR and CRA), 4 avid's
  post-processing starts (one a slice and a tile), 8 avid's block size
  and PCM fields.
- `AvdDecoder` (HEVC: sunxi_cedar's picture handling and `hevc_parse.c`),
  `00_apple_avd` registers HEVC (FFmpeg's codec 173, hvcC parameter
  sets); Main 10 and other formats go to the FFmpeg add-on.

Host check (`m1imac/run/avd/tools/build.sh`: `avd_decode -f` on the
build server; `run/avd/hevc/tools/oracle265.py` runs eiln's model with
her C parser `codecs/libh265.so`; `compare265.py`, `semantic265.py`):

- 163 eight-bit HEVC streams (the Cubie work's JCT-VC HEVC_v1 vectors
  and x265 suite): with `AVD_HEVC_VARIANT=11` **149 word for word** with
  eiln's model (addresses masked); the other 14 only where the model is
  incomplete: no long-term references (LTRPSPS_A, RPS_D), no reference
  list modification (RPLM_A/B), the DPB in the order of the last slice's
  lists, an SPS changed under the same id (RAP_B), RASL pictures after an
  end of sequence (NoOutPrior_A), default weights sent (PPS_A), scaling
  lists sent only in part (SLIST_*, x265 `scaling-list`). With the
  default words 120 are equal (`run/avd/hevc/m2-compare-*.txt`).
- Pictures out: for all 163 streams as many as FFmpeg's framemd5 has.
- Vectors and references for the Mac: `m1imac/run/avd/hevc/vec`
  (`*.265`, `*.nv12.framemd5`, FFmpeg `-flags unaligned -pix_fmt nv12`;
  `bbb1080-hevc` and `bbb2160-hevc`, x265 "fast" 6 and 25 Mbit/s, as
  `.mkv` and `.265`), `run/avd/hevc/runall-hevc.sh` for all of them.

On the M1 iMac (2026-12-04, full image, `avd_decode` against FFmpeg's
framemd5, `m1imac/run/avd/hevc/results/`):

- First run: 157 of 163 byte-exact. Two bugs, fixed: the reference
  picture's last part (the chroma's tile data, 8 bytes for each 16x16
  chroma tile, counts rounded up to powers of two) was avid's guess of a
  few pages by the width, too small at 2560x1600 (DART faults, the bottom
  right of the chroma wrong in P and B pictures: AMP_A/B_Samsung,
  TUSIZE_A_Samsung; H.264 had the same sizes); and a tile with several
  slices hung the pipe (DSLICE_C_HHI, SAODBLK_B_MainConcept): a new CTB
  window and a start of the post-processing pipe only at a tile change
  (the Asahi Linux driver), not at every slice (avid).
- Now **161 of 163** byte-exact with FFmpeg; SAODBLK_A and _B, where
  FFmpeg 6.1 itself is wrong (as on the Cubie), match the conformance
  package's MD5 of the whole decoded file: **163 of 163 correct**. H.264
  still 113 of 113.
- The disputed words, each switched back to avid's on the whole suite
  (`AVD_HEVC_VARIANT`): the deblocking bit 16 as avid has it fails 11
  streams (DBLK_C, DELTAQP_A, ipcm_C/D, POC_A ...), avid's block size
  fields fail even the intra pictures of AMP_A and TUSIZE_A, one start of
  the post-processing pipe a slice times out on 26 streams; the TMVP bit
  makes no difference (161 either way). The defaults are the Asahi Linux
  driver's facts.
- **Through the Media Kit** (`avd_decode -m`, x265 "fast" clips,
  `run/avd/hevc/results/mediakit-decode.txt`), processor time per picture,
  decoder against the FFmpeg add-on: 1080p B_RGB32 1.32 ms against 19.5
  ms, I420 0.99 against 19.6; 2160p B_RGB32 5.0 against 91.7, I420 2.85
  against 94.6. Rate 1080p 467 against 192 pictures/s, 2160p 122 against
  50 (FFmpeg on four to five cores).
- **MediaPlayer** (`play-power.sh`, SMC system power PSTR, idle 19.9 W,
  `results/mediaplayer.txt`): HEVC 1080p 25.0 W on the decoder against
  27.4 W in software, 2160p 25.1 W against 34.8 W (software: eight
  decoding threads at 1.1 cores); H.264 1080p 25.3 against 25.6 W, 2160p
  25.0 against 27.9 W. The rest is MediaPlayer's conversion and the
  app_server scaling to the panel.
- **airTime** 1.0.0-42 (airos-works/airTime 2b9b3de: HEVC in its
  `00_apple_avd` entry; `run/avd/tools/airtime-play.sh`,
  `results/airtime.txt`): 1080p30 and 2160p30 play at 30 pictures a second
  with none dropped; processor time of airTime's threads in 10 s, decoder
  against software: HEVC 0.73 against 7.93 s at 1080p, 4.05 against 28.5 s
  at 2160p; H.264 0.74 against 2.57 s and 4.22 against 12.6 s (at 2160p
  most of the rest is its scaling threads).
- **Soak** (`m1imac/run/avd/tools/soak-hevc.sh`, one hour, 2026-12-04,
  `run/avd/hevc/results/soak-summary.txt`): GLTeapot on the GPU and,
  without a pause, a 2160p I420 and a 1080p B_RGB32 HEVC Media Kit decode,
  the HEVC vectors, the 2160p HEVC and the 2160p H.264 clip against their
  framemd5s: 471 + 175 Media Kit runs complete on `apple_avd`, 20 suites
  161 of 163 each (SAODBLK_A/B: FFmpeg's references), 52 + 52 clip runs
  byte-exact; 856,580 pictures, no timeout, no reset, no DART fault, no
  panic; free memory 15.85 GB before, 15.83 GB after.

### Interrupts instead of polling (#293, 2026-12-05)

Measured on the lab iMac, the same image with the old driver (polling) and
the new one (`m1imac/run/avd/i293-before.txt`, `i293-after.txt`):

| | polled | interrupt |
| --- | --- | --- |
| `avd_decode -m nv12` 1080p, 1802 pictures: processor time | 1.412 s | 1.116 s |
| `avd_decode -m nv12` 2160p, 600 pictures: processor time | 1.757 s | 1.478 s |
| `avd_decode -c` 2160p raw, 600 pictures: system time | 58.0 s | 53.4-54.6 s |
| pipe time a picture, 1080p / 2160p | 2.03 / 8.26 ms | 2.04 / 8.25 ms |
| airTime 1.0.0-42, 10 s of 2160p30 / 1080p30: its threads | 4.10-4.19 s / 0.70 s | 4.22-4.31 s / 0.67 s |

The pipe time (submission to "through") is the same: the wake-up adds
nothing measurable. airTime's own threads did not change beyond noise
(most of their time is not the wait). Output byte-identical: H.264 suite
113 pass, 0 fail, 2 unsupported, HEVC suite 161 pass, 2 fail (SAODBLK_A/B,
as with the polled driver) both ways, the 600-picture 2160p clip 600 of
600. Two interrupts a picture (the H.264 pipe's "done", the
post-processing pipe's "through"); no errors, no other words, no
timeouts or resets in about 40,000 pictures. A decode still looks at the
status register every 20 ms while it waits, so a lost word would cost
20 ms, not a reset. `interrupts false`: polled again, the same output.

### Ten bits, 4:2:2 and VP9 (#294, 2026-12-05)

The pipes decode more than eight bit 4:2:0 H.264 and HEVC Main; as before,
user land builds their words, no firmware (commit 5c55981fbf on
`apple-hwtest`).

- **Ten bits** (HEVC Main 10, H.264 High 10, VP9 profile 2): the header's
  bit depth fields (luma bits 15-18, chroma 19-23); without the header's
  "packed" flag the pipe writes P010 (two bytes a sample, the sample in
  the top ten bits), so the output rows are twice as long; the reference
  pictures' tile data takes two bytes a sample (their tile headers do not
  grow), the line buffers were already made for ten bits. Nothing else:
  weighted prediction, PCM and WPP as for eight bits.
- **H.264 4:2:2** (High 4:2:2, eight and ten bits): the chroma plane has as
  many rows as the luma one (NV16, P210). sunxi_cedar's `h264_parse` takes
  such streams only for a caller that sets `H264State.highProfiles` (the
  Cedar engine does not decode them and leaves it 0).
- **VP9** (`AvdVp9.cpp`, VP 3, "done" 0x20000, "error" 0x10000): the header
  in the order of eiln's avid trace of macOS, its fields from the MIT
  avd-inst.h and (facts only) the Asahi Linux driver: the flag word
  (references and their sign bias, reference mode, frame parallel,
  context refresh, filter, high precision motion vectors, error
  resilience, the last frame's motion vectors, segmentation), eight
  segment feature words, quantiser and loop filter words, the buffers
  kept between frames (probabilities, symbol counts, segment line, the
  last frame's motion vectors), the line buffers, the output, then the
  references (size, scale, the four parts of their pipe's copy); then a
  tile at a time (data address, size, the tile's superblocks) with an exec
  word between, and the post-processing pipe started once a tile. The
  frame's probabilities go to memory in the pipe's layout (1905 bytes; for
  intra frames the key frame partition and chroma mode probabilities,
  libvpx's BSD tables); the pipe writes back the symbol counts (12252
  bytes), mapped to libvpx's FRAME_COUNTS for sunxi_cedar's `vp9_parse`,
  which does the forward updates, the backward adaptation, superframes,
  hidden and shown-again frames and the reference slots. Refused (FFmpeg
  decodes them): profiles 1 and 3 (4:4:4, 4:2:2, 4:4:0), twelve bits,
  pictures under 64x64 or over 4096.
- **Found on the Mac:** the reference scale word has the vertical scale in
  its top half; the Asahi Linux driver's order (horizontal on top) fails
  every picture whose reference has another aspect (vp90-2-05-resize 3 of
  10, vp90-2-18-resize 94 of 100; `AVD_VP9_VARIANT=16` brings it back).
  The other disputed words (one buffer of the last frame's motion vectors
  for reading and writing, as the Asahi driver has it, against eiln's two
  in turn) needed no change: the defaults pass everything.
- **Media Kit:** `00_apple_avd` registers VP9 (FFmpeg's codec 167) and
  takes Main 10, High 10 and High 4:2:2 streams instead of handing them to
  FFmpeg. Ten bit pictures go out as 'P010' (airTime asks for it for ten
  bit streams, for its tone mapping), or rounded to eight bits for 'NV12',
  'I420', B_YCbCr422 and B_RGB32: the Media Kit has no deeper YCbCr colour
  space and the app_server shows none (B_RGBA64 and B_RGB48 exist, but no
  driver or view takes them). 4:2:2 goes out as B_YCbCr422 as it is, as
  4:2:0 (every other chroma row) in the others. A stream whose pictures
  change their size in the middle goes on at the negotiated size (since
  2026-12-05, "Pictures that change their size" below); `avd_decode`
  decodes such streams byte-exact at their own sizes.
- **airTime 1.0.0-43** (airos-works/airTime a7a64d2, main): HEVC Main 10
  and VP9 (profiles 0 and 2) in its `00_apple_avd` entry.

Results on the M1 iMac (full image of 5c55981fbf; `m1imac/run/avd/
results-294/`, `run/avd/clips/`; vectors and clips are not committed):

| Suite | Result |
| --- | --- |
| HEVC Main 10: 10 JCT-VC MAIN10 streams (WP_A/B, WPP_A-F, DBLK_A, INITQP_B), 4 of the Pi's suite (2160p, 1000x562, WPP with slices, 1080p), a film clip, x265 1080p and 2160p | 16 + 2 of 16 + 2 byte-exact (P010 framemd5) |
| VP9 profile 0: the 303 libvpx vp90-2 vectors of the Cubie work | 242 of 242 byte-exact (libvpx MD5s); 61 refused (60 under 64x64, the 19200x108 one) |
| VP9 profile 2: vp92-2-20-10bit-yuv420; libvpx 1080p and 2160p clips of profiles 0 and 2 (tiles, alt-ref superframes, backward adaptation) | 1 + 4 of 1 + 4; vp93 (4:2:2) refused |
| H.264 High 4:2:2: the 12 progressive Hi422FR conformance streams (8 and 10 bit) | 12 of 12 byte-exact (NV16/P210); the 4 interlaced Hi422FREXT refused |
| H.264 High 10 and High 4:2:2 x264 streams (CABAC, CAVLC, B, weighted, 8x8 and scaling lists, 1080p) | 9 of 9 |
| H.264 Main/High eight bit (regression) | 113 pass, 0 fail, 2 unsupported (as before) |
| HEVC Main (regression) | 161 of 163 (SAODBLK_A/B: FFmpeg 6.1 is wrong, as before) |

Through the Media Kit (`avd_decode -m`), processor time a picture, the
decoder against the FFmpeg add-on (`APPLE_AVD_SOFTWARE=1`), B_RGB32:

| Clip | Decoder | Software | Rate (decoder) |
| --- | --- | --- | --- |
| HEVC Main 10 2160p | 5.6 ms (NV12 2.9, P010 3.9) | 136.5 ms | 119 against 32 pictures/s |
| VP9 2160p | 4.8 ms (NV12 2.3) | 29.9 ms | 111 against 90 |
| VP9 profile 2 2160p | 5.9 ms (NV12 2.9, P010 4.1) | 50.6 ms | 110 against 42 |
| VP9 1080p | 1.3 ms (NV12 0.67) | 9.3 ms | 410 against 257 |
| H.264 High 4:2:2 10 bit 1080p | 1.8 ms | 25.3 ms | 331 against 145 |

airTime (`run/avd/tools/airtime-play.sh`, the cross-built 1.0.0-43):
2160p30 HEVC Main 10 and VP9 and 1080p30 VP9 at 30 pictures a second, none
dropped, on "Apple M1 video decoder"; processor time of airTime's threads
in 10 s, decoder against software: HEVC Main 10 2160p 3.06 against
15.1 s, VP9 2160p 1.73 against 4.87 s.

Soak (`run/avd/tools/soak-294.sh 20`, `run/avd/results-294/soak/`): 20
minutes with GLTeapot on the GPU and the performance counters counting,
without a pause: a 2160p HEVC Main 10 (I420), a 2160p VP9 (B_RGB32) and a
1080p VP9 profile 2 ('P010') Media Kit decode (205, 128 and 137 runs, all
complete on `apple_avd`), the 2160p VP9 clip, a 2160p Main 10 stream, the
ten bit 4:2:2 Hi422FR13, the 2160p H.264 clip against their references
(23, 151, 3753 and 15 runs, all byte-exact) and the vp90-2-0* vectors (15
suites, 162 of 162 each): about 183,000 pictures, no timeout, no reset,
no DART fault; free memory 14.39 GB at the start, 15.36 GB at the end.

Test steps (the vectors: `m1imac/run/avd/hevc10/vec`, `run/avd/vp9/vec`
and `vec10`, `run/avd/h264x/vec` and `conf`, clips `run/avd/clips` with
`make.sh`; copy them to `~/avd` after every install):

	avd_decode -q -c f.p010.framemd5 f.265          # HEVC Main 10
	DIR=~/avd/vp9 runall-vp9.sh 'vp9*'               # every VP9 vector
	avd_decode -q -c f.framemd5 h264-hi422-*.264      # NV16 / P210
	avd_decode -m p010 clips/bbb2160-hevc10.mkv       # Media Kit, 'P010'
	sh soak-294.sh 20                                  # all at once, GPU busy

### Not done, and how

1. **The pipe's own caches between clients.** The DART keeps clients
   apart; whether the pipe keeps anything of one client's picture (line
   buffers, reference caches) for the next is not known. Pictures of
   different clients interleave byte-exact in the soaks.
2. **HEVC 4:2:2 and 4:4:4, twelve bits**: done (2026-12-05, below); the
   range extension's coding tools (transform skip extensions, implicit and
   explicit RDPCM, cross-component prediction, chroma QP offset lists,
   extended precision, persistent Rice adaptation, ...) are refused and
   go to FFmpeg: their words are not known. **VP9 profiles 1 and 3, twelve
   bits**: not decoded by the M1's pipe in any way tried (below).
3. **Pictures that change their size in the middle of a Media Kit stream**:
   done (2026-12-05, below).
4. **Fields** (interlaced H.264, the Hi422FREXT conformance streams) are
   still FFmpeg's.

### Pictures that change their size (2026-12-05)

The Media Kit negotiates a decoder's output once; a stream whose pictures
change their size later (adaptive streaming, VP9's reference scaling,
joined clips) ended there in `00_apple_avd` and `00_sunxi_cedar`
(B_MEDIA_BAD_FORMAT). Both add-ons now copy such a picture in the
negotiated colour space at its own size and scale it to the negotiated
size (`sunxi_cedar/frame_scale.c`, shared: bilinear, each channel on its
own, chroma at its own resolution, for I420, NV12, P010, B_YCbCr422 and
B_RGB32); the first such picture is reported once on stderr ("the
pictures changed to 640x360; scaled to 1280x720"). sunxi_cedar's halved
output (`fHalf`) scales from the whole picture; a ten bit picture where
eight bit planes were negotiated (or the reverse) still ends the stream
there, as its planes' layout follows the bit depth. Not tried on the
Cubie: its add-on builds (arm64), and its path is the same code.

Tested on the Mac (`avd_decode -m <space> -o out`, which now writes what
the Media Kit hands out; streams `m1imac/run/avd/resize/make.sh`: segments
of the bbb clip joined by FFmpeg's concat demuxer; the reference is
FFmpeg's decode of each picture at its size put through the same
`frame_scale.c` on the build host):

| Stream | Sizes | Spaces | Result |
| --- | --- | --- | --- |
| H.264, Matroska | 40 at 1280x720, 40 at 640x360, 40 at 1920x1080 | NV12, I420 | 120 pictures, byte-exact |
| HEVC, Matroska | the same | NV12, I420 | 120, byte-exact |
| HEVC Main 10, Matroska | 30 at 1280x720, 30 at 960x540 | P010 | 60, byte-exact |
| VP9, vp90-2-05-resize (WebM) | 352x288, 282x173 (odd), 352x288 | NV12, I420 | 10, byte-exact (before: 3 pictures, then "Bad media format") |
| the H.264 stream | | B_RGB32, B_YCbCr422 | 120; PSNR against FFmpeg's bilinear scale per segment 42.5 / 33.9 / 40.1 dB (RGB: the 360-row segment is converted with BT.601, FFmpeg's with BT.709), 51.5 / 48.1 / 48.2 dB (4:2:2) |

Streams that keep their size are copied as before (two H.264 and HEVC
1080p clips byte-exact through the Media Kit; bbb1080 459 pictures/s).
Scaling costs the copy into a buffer and a pass over it: 1280x720
B_RGB32 at about 210 pictures/s on one core.

### HEVC 4:2:2, 4:4:4 and twelve bits; VP9 profiles 1 and 3 (2026-12-05)

The VP pipe decodes HEVC's range extension formats: 4:2:2 and 4:4:4 at 8,
10 and 12 bits, as the Asahi Linux driver's comment says ("we can do up to
4:4:4 12 bit"). What it takes:

- **The header**: the chroma format and bit depth fields as for Main 10
  (nothing else changes for the formats).
- **4:4:4 output**: Cb and Cr in pairs, a pair for every luma sample (NV24,
  P410, P412): the chroma's row length word twice the luma's (with the
  luma's the pipe wrote half a row of pairs over the next; found on the Mac
  by dumping its output, `AVD_DUMP_RAW`).
- **Twelve bits**: two bytes a sample, the sample in the top twelve bits
  (P012); the line buffers sized for twelve bits.
- **The reference pictures**: the chroma's tile headers at the end of the
  reference picture are counted by the chroma's own 16x16 tiles: twice as
  many for 4:2:2, four times for 4:4:4. With 4:2:0's count, 4:2:2 at 1280x720
  fitted by chance and 4:4:4's predicted pictures were wrong (the intra ones
  right).
- **The parser** (`hevc_parse`, shared with sunxi_cedar): the caller says
  which formats its engine decodes (`HevcState.highProfiles`: Cedar none,
  apple_avd 4:2:2, 4:4:4 and twelve bits); the VUI is read past to the SPS
  and PPS extensions, and a stream that uses any coding tool of the range
  extension or SCC is refused (the multilayer, 3D and reserved extension
  bits are ignored, as decoders have to: HEVC Main's PS_B_VIDYO_3 has
  some). Four bits of the M1's pipe that would switch those tools on are
  not known; most of the RExt conformance streams use them.
- **The Media Kit add-on** takes these streams: P010 (twelve bits as P012),
  NV12, I420, B_YCbCr422 and B_RGB32 (4:4:4 as 4:2:2 or 4:2:0 by every
  other chroma sample and row).

Results on the Mac (`m1imac/run/avd/rext/`: `make.sh`, `runall-rext.sh`,
`regress-avd.sh`; the RExt conformance streams from the ITU's
`draft_conformance/RExt`, references FFmpeg 6.1's framemd5 in the matching
format):

| Streams | Result |
| --- | --- |
| x265 1280x720 4:2:2 8/10/12 bit, 4:4:4 8/10/12 bit, 4:2:0 12 bit; 1920x1080 4:4:4 10 bit and 4:2:2 12 bit; 3840x2160 4:2:2 10 bit; 1000x562 4:4:4 | 11 of 11 byte-exact (NV16, P210, P212, NV24, P410, P412, P012) |
| RExt conformance (49) | 5 byte-exact (ADJUST_IPRED_ANGLE_A 4:2:2 10 bit, GENERAL_8b/10b/12b_420, IPCM_A 4:2:2); 34 refused for their coding tools; 10 without a reference (4:0:0, 16 bit, FFmpeg cannot) |
| Media Kit (`avd_decode -m`) | 4:2:2 10 bit, 4:4:4 8 bit, 4:2:0 12 bit on "Apple M1 hardware HEVC decoder" in all five spaces; P010 of 12 bit equal to FFmpeg's P012, luma and the chosen chroma samples equal to FFmpeg's |

Regressions (the same image's avd_decode): H.264 113 pass, 0 fail, 2
unsupported; HEVC Main 161 of 163 (SAODBLK_A/B as before); Main 10 16 of
16 plus the two clips (600 and 300 pictures); VP9 242 of 242 profile 0
vectors and vp92-2-20-10bit-yuv420 (61 refused, as before), the 2160p
VP9 and 1080p profile 2 clips; H.264 High 10 / 4:2:2 9 of 9 and 12 of 12.

**VP9 profiles 1 and 3** (4:2:2, 4:4:0, 4:4:4) **and twelve bits**: the
first picture times out in the pipe whatever the header says: the chroma
format field of the frame (2 or 3), the Asahi Linux driver's word (format
1, the profile in bits 19-23), both, and with line buffers twice the size
(`AVD_VP9_HIGH=7` and `AVD_VP9_VARIANT` 32, 64, 128 in avd_decode; libvpx's
vp91-2-04-yuv422/444, vp93-2-20-10bit-yuv422 and our 1280x720 4:2:2/4:4:4/
4:4:0 and 12 bit streams). The pipe writes nothing of the picture. Apple's
own decoder on the M1 is not known to do them either; they stay refused
(FFmpeg decodes them).

## CPU performance counters (2026-12-05)

Cycle and instruction counts per thread, per team and per CPU from the
M1's own performance monitor (commit 7968581779 on `apple-hwtest`), and
the `pmcstat` tool. Sampling for `profile` by the counters' overflow
interrupts since the same day (below).

The M1's PMU is Apple's own, not ARM's PMUv3: ten counters per core,
`PMC0_EL1` (cycles) and `PMC1_EL1` (instructions retired) fixed,
`PMC2`-`PMC9` programmable with events chosen in `PMESR0/1_EL1`;
`PMCR0_EL1` switches them on and says how an overflow interrupts (FIQ:
`PMCR0` bit 11, the interrupt the AIC code turns off), `PMCR1_EL1` at
which exception levels each counter counts (a byte a level, a bit a
counter). The register facts are m1n1's (MIT, `src/cpu_regs.h`,
`proxyclient/experiments/lap.py`).

- **Kernel, generic** (`src/system/kernel/cpu_counters.cpp`,
  `headers/private/kernel/cpu_counters.h`): a backend of an architecture
  (start, stop, read the cycle and instruction counters, which CPUs are
  efficiency cores) registers itself; nothing else of this runs without
  one. While counting is on, every context switch (`switch_thread()`)
  gives what the counters went up by since the last one to the leaving
  thread and its team (atomically: several CPUs run a team's threads), and
  per CPU. A thread that exits counts its last slice first; a team that
  is gone adds its own and its children's figures to its parent's
  "children" (in `team_remove_team()`, as the dead children's times), so
  a program can read what a command it ran counted. Reads first count the
  running threads' slices on every CPU (an inter-processor call), so a
  running thread's figures are up to date. A counter that went down (a
  core powered off, or a wrap after days) makes that slice count nothing.
- **User interface**: the generic syscall subsystem `cpu_counters`
  (`headers/private/system/cpu_counters_defs.h`): info, start, stop (a use
  count: counting runs while a caller that started it has not stopped
  it), a thread's, a team's, a team's children's and each CPU's figures:
  cycles, instructions, and the part of each on efficiency cores. It
  exists only where a backend registered.
- **Apple backend** (`arch/arm64/arch_cpu_counters_apple.cpp`): PMC0 and
  PMC1 on in `PMCR0`, counting at EL0, EL1 and EL2 in `PMCR1`, no
  interrupts; registered from `arch_cpu_init_post_modules()` only when
  every CPU's MIDR has Apple's implementer code (0x61): other arm64 boards
  and other architectures register nothing, and their context switch
  only reads a flag that stays false.
- **`pmcstat`** (`src/bin/pmcstat`, in arm64 images): `pmcstat command`
  runs a command and prints its cycles, instructions, instructions a
  cycle, the performance and efficiency cores' shares, its processor time
  and the average clock that gives; `-p team`, `-t thread` the figures of
  a running team or thread while counting is on (`-1` switches it on,
  `-0` off), `-s seconds` each CPU's over that time, `-i` what there is.

Results on the M1 iMac (`m1imac/run/pmu/`, the test program
`run/pmu/pmc_loop.c`, a loop of "subs; b.ne"):

| Test | Cycles | Instructions |
| --- | --- | --- |
| `pmcstat pmc_loop loop 1e9` | 1,002,108,823 (2.98 GHz over 0.336 s) | 2,002,702,290 (IPC 1.998) |
| four threads of it | 4,004,687,671 | 8,003,999,421 |
| eight threads | performance cores 5.31 * 10^9, efficiency 2.70 * 10^9 | 10.60 and 5.40 * 10^9 |
| the loop in 200 parts, 5 ms sleeps between (deep WFI, switches) | 1,003,573,832 | 2,003,635,549 |
| 10^6 `get_thread_info()` calls | 966,685,357 | 1,008,377,663: about 1,000 a call, the kernel's (EL2) counted |
| `pmc_loop self 1e9` (its own thread, through the syscall) | 1,000,362,337 | 2,000,220,940 |
| `pmcstat -s 1` with two threads of the loop | the two busy cores 2,988,042,346 each (2.988 GHz, the performance cluster's top) | IPC 2.000; idle efficiency cores in WFI count almost nothing |
| `pmcstat -p` of a running loop, twice | 1.49 then 2.39 * 10^9 | up to date at each read |

The 20 minute soak of the video decoder (`soak-294.sh`, above) ran with
counting on: the kernel team (the idle threads with it) counted 3.45 *
10^12 cycles, nothing went wrong.

On another arm64 machine: the same image booted in QEMU (`virt`, four
Cortex-A72; `tools/apple-silicon/qemu-image-test.sh`): no "cpu counters"
line in the syslog (the Mac's says "cpu counters: Apple PMU"), and
`pmcstat -i` says the processors have no performance counters the kernel
knows.

### Sampling for `profile` by cycles or instructions (2026-12-05)

`profile -e cycles|instructions [-p period] command` samples a program
every `period` (default 1,000,000, at least 100,000) processor cycles or
instructions retired of each of its threads, instead of every timer tick;
the output counts in those events ("tick interval: 1000000 cycles", "hits
in cycles"). Not with `-a` (the system profiler keeps its timer).

- **The overflow interrupt** (m1n1's MIT register facts): a counter set to
  2^47 - n counts n events until its bit 47 is set; with its PMI bit
  (`PMCR0` bit 12 + counter) and `PMCR0`'s interrupt mode 4 (FIQ) that sets
  `PMCR0.IACT` and raises an FIQ, `PMSR` bit n says which counter. Seen
  with `pmcstat -T preset spin [counter]` (a lab test of the syscall
  subsystem, pinned to one CPU): preset 2^47 - 100,000 and a spin of
  10^6 cycles gave one interrupt, the counter at 2^47 + 626 afterwards
  (it counts on), PMSR 0x1; a preset with bit 47 set interrupts at once.
- **The kernel**: the AIC's FIQ handler asks the Apple backend
  (`arm64_apple_cpu_counters_fiq()`) after the IPI and the timer; the
  backend's `sample_arm`/`sample_disarm` hooks (`cpu_counters.h`) arm the
  cycle (PMC0) or instruction (PMC1) counter of the CPU a profiled thread
  runs on when it is scheduled, and disarm it, keeping what is left of
  the period, when it leaves (`user_debug_thread_scheduled/unscheduled`,
  as the profiling timer). At the interrupt `user_debug_counter_overflow()`
  takes the sample as the timer's `profiling_event()` does and arms the
  counter again. A full buffer is flushed on the way out of the interrupt
  only when user code was interrupted (the backend reads the FIQ's
  frame): a first version flushed from the kernel too, as the timer path
  does on arm64 (`arch_debug_get_interrupt_pc()` is NULL there), and a
  `profile -k` of a program in system calls left its thread stopped
  holding something `ps` needed (the Mac had to be restarted). From the
  kernel the flush waits for the end of the system call.
- **Counting goes on**: a counter preset for sampling no longer counts
  from where it was, so the backend's `read()` gives running counts (what
  was counted before it was set plus what it counted since); `pmcstat`
  counts the same while the profiler samples (below). FIQs are masked
  with interrupts (DAIF.F with I), so no sample is taken inside a spin
  lock; an overflow interrupt that keeps coming while the counter is not
  due (1,000 in a row) switches sampling off for good, with a syslog line.
- **ABI**: `debug_nub_start_profiler` gained `counter` and
  `counter_period` at its end (`<debugger.h>`); a message that ends before
  them (older senders) asks for the timer. `cpu_counters_info` gained
  `sampling` and `overflows` (`pmcstat -i`: "sampling for the profiler
  (profile -e): n samples so far"); the kernel takes the smaller
  structure of older callers.
- **Elsewhere**: no backend can sample, `profile -e` gets "Operation not
  supported"; nothing is armed, and the AIC code is the Apple machines'
  only. In the arm64 QEMU (`virt`, Cortex-A72) the image says "no
  performance counters the kernel knows" and `profile -e cycles` fails
  so, as expected. x86_64 builds (kernel, `profile`, `pmcstat`).

Results on the M1 iMac (`m1imac/run/pmu/pmc_profile.c`: equal time in a
two-instructions-a-cycle loop and in a pointer chase through 64 MiB):

| Run | Result |
| --- | --- |
| `profile ./pmc_profile split 2` (timer, before and after) | 1,001 / 992 ticks of 1 ms: spin_fast 50.1 %, chase_slow 49.7 % |
| `profile -e cycles` | 5,924 ticks of 10^6 cycles (5.92 * 10^9, 2.96 GHz over 2 s): spin_fast 50.1 %, chase_slow 49.7 % |
| `profile -e instructions` | 6,157 ticks of 10^6 instructions: spin_fast 96.3 %, chase_slow 3.7 %; with the main thread 6.75 * 10^9, `pmcstat` of the same run 6.80 * 10^9 |
| `pmcstat profile -e cycles -p 200000 ...` | `pmcstat` 6.50 * 10^9 cycles with the sampling as without it (6.51) |
| `pmcstat -s 2` while eight threads are sampled every 100,000 cycles | the efficiency cores 2.03 GHz, the performance cores 2.91-2.99 GHz, IPC 1.02-1.05: the running counts right |
| eight threads, period 100,000 | about 400,000 samples in 2 s, none dropped |
| 20 runs of eight threads killed mid-way (`kill -9` of the program or of `profile`) | 6.0 million samples; afterwards no interrupt (the count still 5 s later), no "do not stop" line, nothing left running |
| `profile -k -e cycles ./pmc_loop syscalls` (the case that hung the first version) | finished: 72.6 % `do_sync_handler` (the system call's exception entry), 25.2 % `_get_thread_info` |
| `profile -e cycles` of GLTeapot (a GUI program drawing on the GPU, `-S`) | 21,544 ticks: `__tls_get_addr` 30.3 %, `GLObject::Draw` 30.0 %, `_glapi_get_current` 7.7 % (libglvnd's dispatch looks its thread-local state up through `__tls_get_addr` at every GL call: airos-works/haiku#336) |

Not done: the system-wide mode (`profile -a -e`, the system profiler's
per-CPU timers), events of PMC2-9 (cache misses, branch mispredictions:
the event numbers are facts of the Linux driver's table, 2-3 days with a
test each), another backend (x86's architectural counters, about a week),
and the arm64 timer path's flush from the kernel (it can stop a thread in
a system call the same way: the same "user code" test would do there, but
it changes every arm64 machine: airos-works/haiku#335, with the lost last samples of a main thread that spins).

## The NVRAM, read only (2026-12-05)

The Mac's NVRAM (what macOS' `nvram` shows: the startup disk, the startup
chime's volume, the language, auto-boot, ...) is the "nvram" partition of
the SPI NOR flash: 1 MiB at 0x700000, behind the controller at 0x235104000
(`apple,spi`, chip select 0, 25 MHz from a 200 MHz clock), which m1n1
names in the device tree's alias `nvram` from Apple's.

- `src/add-ons/kernel/drivers/misc/apple_nvram`: `/dev/misc/apple_nvram`
  reads as the raw partition. At the first open it powers the controller
  (domain spi1), selects its pins, reads the whole partition with the
  flash's READ command (0x03) and switches the domain off again if it was
  off; the bytes stay in memory until the last close. **There is no write
  path**: the device opens only read-only (`O_RDWR`/`O_WRONLY`: "Operation
  not allowed"), its write hook refuses, and READ is the only command in
  the source (no write enable, erase or program). The SPI part follows
  OpenBSD's aplspi.c (ISC).
- `src/bin/nvram`: `nvram` prints the current bank's variables like
  macOS' `nvram -p` (bytes outside printable ASCII as `%xx`); `nvram
  boot-volume auto-boot` only those; `-v` the banks and each variable's
  kind (`common:`/`system:`); `-x` everything escaped; `-f file` a saved
  copy. Formats after Asahi's MIT apple-nvram crate (asahi-nvram): v3
  (banks of 64 KiB, store header "3VVN", the highest generation current,
  CRC-checked records) and the older CHRP v1/v2. The values of
  `preferred-networks`, `current-network`, `BluetoothUHEDevices` and
  `BluetoothInfo` (macOS' Wi-Fi passwords and Bluetooth link keys) are
  never printed, only their sizes.

Seen on the lab iMac: 16 banks, 8 in use (generations 919 to 926), the
current one with 42 variables; 1 MiB read in 1.09 s. All 38 values that
can be shown are byte for byte what Fedora's `asahi-nvram read` printed a
few minutes earlier (the 4 with keys not compared). A write to the device
is refused at open.

	nvram -v | head; nvram boot-volume SystemAudioVolume auto-boot
	echo x | dd of=/dev/misc/apple_nvram      # "Operation not allowed"

## The install on the internal SSD

- Partition 10 "airOS" (blocks 89056006 to 98784773, 37 GiB) was made in free
  space with `sgdisk` from Fedora; the table before that is in
  `state/ref/gpt-before-airos.bin`. An image goes in from Fedora:
  `gzip -c image | ssh ... 'gunzip | sudo dd of=/dev/disk/by-partlabel/airOS'`.
- `state/apple_nvme.settings` holds the driver settings with that range; the
  build directory's `UserBuildConfig` names it (`APPLE_LAB_NVME_SETTINGS`).
- A bundle without a boot archive (`lab.sh bundle --efi <loader>`, then
  `lab.sh boot`) boots the install as a hypervisor guest: the loader finds
  the SSD's system first.
- Standalone: in Fedora, `sudo grub2-reboot airos && sudo systemctl reboot`.
  There is no console then. A file `/boot/home/run-once.sh` on the install is
  run once at the next boot, its output kept in `run-once.log`; end it with
  `shutdown -r` and the Mac comes back to Fedora by itself.
- `run/nvme/` has the reference checksums (`sentinels*.txt`, `fedref.sh`):
  ranges outside the air/OS partition that must never change.
- **A stall seen twice, natively (2026-12-02, full image of `apple-hwtest`
  with the vm_page change #243):** `sync` never returned, and every read
  that missed the cache waited too (`dd` of the raw disk, the syslog);
  the kernel thread "apple_nvme scheduler 1" ran without pause (485 s of
  CPU in 8 minutes), "apple_nvme notifier" waited, nothing more reached
  the syslog. Once at the restart's `sync` two minutes after the first
  boot of a new image, once at a `sync` a minute after a boot that
  replayed the log; both times after a Media Kit recording to a file
  that was then removed, the light sensor opened and closed before. Not
  seen again in about 20 tries of the same sequence and of plain writes,
  with and without the light sensor, after clean and unclean starts,
  natively and as a guest. Only a power cycle ends it.
  **Cause (#269, fixed in the I/O scheduler):** BFS writes its superblock
  as 512 bytes at offset 512, which on this 4 KiB disk is a write of part
  of a block: the block is read, then written, and between the two the
  operation waits in its owner's list with the driver's only DMA buffer.
  When the iteration that prepared it had gone on to another thread with
  a request, every following iteration started with that thread again,
  found nothing free and ended empty: a loop that never gave the waiting
  write its turn. Any sync while something else used the disk could end
  there. Reproduced at will since: `tools/apple-silicon/nvme-stress-269.sh
  sync 120`, copied to the Mac (three readers of the raw disk while a file
  is created, removed and synced in a loop), hung the old kernel within a
  second; with the fix 4 runs of 120 s made about 3000 syncs each, and
  `nvme-stress-269.sh raw 120 /dev/disk/nvme/0/9` (rewrites the unused
  bytes 2048 to 2559 of the partition's first block with what they hold)
  10426 such writes. Should the scheduler ever again find nothing it can
  start, it logs "I/O scheduler apple_nvme 1: ... iterations in a row
  started no operation" with its owners, requests and buffers, every 10 s
  while it lasts, and stops spinning.

## Setting it up

`/mnt/Documents/AppleSiliconLab.txt` is what the owner did: macOS settings,
the Asahi installer, the Pi. What came after is in the m1n1 fork's `AGENTS.md`
and in `tools/lab.sh`.

## The GRUB entry's loader must match the image

GRUB's "air/OS" entry starts `EFI/airos/haiku_loader.efi` on Fedora's EFI
system partition, not a loader from the install. A loader older than the
installed image may not read it: on 2026-12-02 the loader of 12-01 could not
decompress the full image's zstd packages ("Failed to decompress chunk data:
Operation not supported") and stopped in its boot menu with no volume. That
looks like a hang from outside: no network, 18 W, and power cycles did not
help while GRUB kept choosing the entry. `lab.sh ssd` now copies the loader of
the same build directory to the EFI partition with every install.

Seeing such a boot needs the hypervisor and m1n1's knowledge of the EFI
partition: `lab.sh bundle --var "chosen.asahi,efi-system-partition=<PARTUUID>"`
(without it U-Boot falls back to the disk's first EFI partition, here an old
Haiku loader on partition 4), then `tools/pi/grub_pick_first.sh` holds the
up arrow from GRUB's first line to stop its countdown (drawing the menu over
the serial line takes longer than the timeout).

## The product image and the SSD's write rule (2026-12-04)

Branch `apple-generic`: the loader's check for unsupported chips, the
SSD's write rule without settings (`gpt_policy.h`), `xhci` leaving PCIe
controllers behind a DART alone, the product image (no lab variables;
airos-ci target `apple`). Host-tested only (`tools/apple-silicon/dtb-check.sh`).

### Results (2026-12-04, lab iMac)

- The first try hung as a guest right after "3 namespaces": the driver read
  the partition table from Init(), which holds its lock, through ReadWrite(),
  which takes it again. Fixed (`_ReadWriteLocked()`); a lab image with
  `APPLE_LAB_NVME_SETTINGS` never takes that path, which is why no lab boot
  had shown it.
- **Product image** (`build-generic-airos/airos-apple.img`, branch rebased on
  master 42baea0553): as a guest and natively (GRUB entry, syslog read back
  from Fedora): desktop at 200 %, "partition 10 (blocks 89056006 to
  98784773) is air/OS's: writable", the file system grew to 37 GiB,
  `apple_firmware_import` installed the Wi-Fi, Bluetooth, camera and light
  sensor files, Wi-Fi firmware up (no saved network: a product image), DCP,
  ISP up; no serial shell.
- **Write rule** (lab image without `apple_nvme` settings): guest and native:
  writes of a block's own contents to block 89056005 (Fedora's root, just
  before), 98784774 (just after) and 100000000 (a Linux partition) refused
  ("outside what may be written"), a two-block write across the end cut at
  the boundary; 64 MiB and 256 MiB files written and synced, a file written
  as a guest read back natively with the same MD5; `fstrim /boot` trimmed
  26.6 GiB. The 14 reference ranges (`run/nvme/sentinels.txt`) hash the same
  before, after the guest run, after the native run and after the product
  boots (`run/nvme/sentinels-*-generic*.txt`).
- **USB stick**: Fedora's U-Boot has `boot_targets` "nvme usb" and `bootcmd`
  "bootflow scan -b": its EFI boot manager entry (Fedora's shim on p7) first,
  then `EFI/BOOT/BOOTAA64.EFI` on p4 and p7, then the stick. Natively with
  the stick in, Fedora started. As a guest, stopped at U-Boot's prompt
  (`tools/pi/uboot_stop.sh`-style key presses on the virtual UART),
  `bootflow select 3; bootflow boot` started the stick's loader, which booted
  the stick's BFS partition (`/boot` on `/dev/disk/usb/0/0/1`). Nothing on
  the internal disk, Fedora's ESP, GRUB or the NVRAM was changed; the stick
  holds the ESP-less lab image again.

### Test steps

1. **The product image boots** (no lab overlay: no serial shell, no network,
   so natively and judged by the screen, or as a hypervisor guest by its
   serial log): `lab.sh ssd build-generic-airos/airos-apple.img` writes it
   into the airOS partition with the build's loader on Fedora's ESP, then
   `lab.sh airos`. Expect the desktop at 200 %, Wi-Fi firmware imported
   (the Network preferences list networks), GPU (GLInfo).
2. **The SSD's write rule**, as a hypervisor guest first (`lab.sh bundle
   --efi <loader>; lab.sh boot`) with the product image on the SSD: the
   syslog says "partition 10 (blocks 89056006 to 98784773) is air/OS's:
   writable" (the lab's partition is named airOS) and nothing else; the BFS
   volume mounts read-write, grows on first boot; `dd` to a raw block of
   another partition (`/dev/disk/nvme/0/raw` at block 1000) is refused
   ("outside what may be written"); `fstrim /boot` works; the reference
   ranges (`run/nvme/fedref.sh`) are unchanged afterwards. Then the same
   natively.
3. **Rule variants without touching the table**: none needed on the Mac
   (gpt_test.cpp covers them); never rename or retype partitions on the lab
   Mac for this.
4. **The loader's check lets the M1 through**: every boot above; the
   "not supported" path cannot be seen without another Mac.
5. **U-Boot starts a USB stick's loader**: a stick made as INSTALL.md
   says (ESP with `BOOTAA64.EFI`, BFS partition), on the back-left port,
   with the catcher stopped and Fedora's stage 2: does U-Boot start the
   stick before Fedora's ESP? Watch with the hypervisor's log first
   (`lab.sh bundle` without `--efi`, U-Boot's own boot order). If it
   does, Fedora no longer starts while the stick is in: take it out
   afterwards.
