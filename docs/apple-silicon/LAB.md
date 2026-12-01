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
- No sshd: the minimum image has neither OpenSSL nor `grep`/`sed`, which the
  arm64 OpenSSH package needs (libedit too). `mcp_server` runs commands and
  moves files; an image with the regular package set can carry sshd.
- The minimum image has no `sed`, `grep`, `tar` or `nc`: filter on the build
  server.

## What only a lab image may contain

`APPLE_LAB_IMAGE = 1` (the default of `tools/apple-silicon/UserBuildConfig`)
and the `APPLE_LAB_*` variables make an image for one machine in one lab. An
image for anyone else is built with `APPLE_LAB_IMAGE = 0` and none of them,
and so has none of this:

| What | Why not |
| --- | --- |
| Apple's Wi-Fi firmware (`APPLE_LAB_WIFI_FIRMWARE`) | it is Apple's; a user's own copy is on their Mac's EFI system partition |
| the saved Wi-Fi network (`APPLE_LAB_WIRELESS_NETWORKS`) | a passphrase |
| `mcp_server` settings (`APPLE_LAB_MCP_SETTINGS`) | `mcp_server` is in every image but off; these switch it on with a token known outside the machine: remote control of the machine for whoever has the image |
| the serial shell (`apple_serial_shell`, `debug_serial`) and the lab boot script | a shell without a password on a wire; a script that runs whatever is left in `/boot/home/run-once.sh` |
| `apple_nvme` settings with `writable true` and a block range (`APPLE_LAB_NVME_SETTINGS`) | the range is that of one disk's partition; a user's install gets its own from the installer |
| a run-once script (`APPLE_LAB_RUN_ONCE`) | lab only |

The lab's image files (`build/airos-apple-minimum.image`, the stick, the
SSD's partition) therefore never leave the lab, and nothing under `state/`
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
- **No importer yet** for a user's own firmware. The plan
  (`state/pcie-wifi-plan.md`, 3.4): the Asahi installer left the files in
  `vendorfw/firmware.tar` (or `.cpio`) on the EFI system partition that
  holds `m1n1/boot.bin`, the one `/chosen` names in
  `asahi,efi-system-partition`. A program at boot would mount that
  partition read-only, take the files named after the Wi-Fi node's
  `brcm,board-type` (`brcmfmac*-pcie.apple,santorini*` here: the five files
  the lab has) into the directory above, and bring the interface up again,
  which makes the driver try once more. It needs the device tree in user
  land, which nothing offers yet. Until then an image without
  `APPLE_LAB_WIFI_FIRMWARE` has no Wi-Fi on a Mac.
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

## Setting it up

`/mnt/Documents/AppleSiliconLab.txt` is what the owner did: macOS settings,
the Asahi installer, the Pi. What came after is in the m1n1 fork's `AGENTS.md`
and in `tools/lab.sh`.
