# Installing air/OS on a Mac with Apple M1

This is for owners of a Mac with the **Apple M1** chip: the Mac mini (2020),
the MacBook Air (2020), the 13-inch MacBook Pro (2020) and the 24-inch iMac
(2021, two or four ports). Macs with an M1 Pro, Max or Ultra, an M2 or any
later chip cannot run air/OS yet: its loader says so on the screen and goes
back to the firmware (see [MACHINES.md](MACHINES.md)).

air/OS is installed **beside macOS**, which stays as it is and remains the
way back. Nothing is erased, but the steps change your disk's partitions:
**back up your Mac first.**

Every step is marked:

- **[tested]**: done on the lab's M1 iMac (iMac21,2, two ports), as written
  or as noted;
- **[untested]**: written from the tools' documentation and source, not yet
  done by anyone on a Mac. Expect surprises there.

air/OS is experimental on these Macs. What works on which model is in
[MACHINES.md](MACHINES.md); in short: on a MacBook the built-in keyboard and
trackpad do not work yet (bring a USB keyboard and mouse, and a USB-C
adapter), there is no battery gauge, and the speakers are never used (the
headphone jack is).

## What you need

- A Mac with the M1, running **macOS 13.5 or later**, and an administrator
  account.
- **About 30 GB of free space** on the internal disk: 3 GB for the boot
  pieces the installer adds, the rest for air/OS (at least 4 GB; it grows to
  fill its partition).
- From the air/OS downloads (<https://airos.works>, the GitHub release
  `image-apple-<date>-<commit>`):
  - `airos-apple.img.xz`: the system, a compressed image of one partition
    (BFS file system, 3 GiB unpacked);
  - `airos-apple-loader.efi`: the boot loader, for the EFI system partition.
  - The `.sha256` files of both, to check the downloads.
- An Internet connection on the Mac for the first step.
- On a MacBook: a USB keyboard and mouse on a USB-C adapter.
- On a Mac mini: a display on HDMI that is on when the Mac starts.

## How the Mac starts it

    Apple's boot loader -> m1n1 -> U-Boot (UEFI) -> EFI/BOOT/BOOTAA64.EFI
                                                    = airos-apple-loader.efi
                                                 -> air/OS from its partition

A Mac starts only what Apple's boot loader accepts. The Asahi Linux
project's installer sets that up from macOS: a small macOS volume (the
"stub") that starts m1n1, which starts U-Boot from an EFI system partition
(ESP) of its own. U-Boot provides UEFI and starts `EFI/BOOT/BOOTAA64.EFI`
from that ESP. That file is air/OS's loader, which starts air/OS from the
partition you copy the image into. The ESP also receives the Mac's own
Wi-Fi and Bluetooth firmware from the installer, which air/OS takes from
there at its first start.

air/OS uses the Asahi installer as any user does; it is not an Asahi Linux
product, and the Asahi Linux project does not support it: please do not
report air/OS problems to them
(<https://github.com/airos-works/haiku/issues> instead).

## Install from macOS

All of these steps are done in macOS, in the Terminal application.

### 1. The UEFI environment (Asahi installer) [untested]

In Terminal:

    curl https://alx.sh | sh

The installer asks for your password, then shows what is on your disk.

1. If there is not enough free space, choose **r** ("Resize an existing
   partition to make space for a new OS") and shrink macOS so that at least
   30 GB are free. Resizing can take a while.
2. Choose **f** ("Install an OS into free space").
3. From the list of operating systems choose **"UEFI environment only
   (m1n1 + U-Boot + ESP)"**.
4. Name it `air/OS` when asked.
5. Follow the installer's instructions to the end: it shuts the Mac down,
   you start it while holding the power button, pick the new volume in the
   startup options and confirm the security settings it asks for in the
   recovery system. This sets up the stub's boot policy; it does not touch
   macOS.

What this leaves: a 2.5 GB macOS stub volume named air/OS, a 500 MB EFI
system partition after it (with m1n1, U-Boot and the Mac's firmware files),
and the rest of the free space untouched. The installer picks the system
firmware of macOS 13.5 for the stub on every M1 Mac; that is the firmware
air/OS's display, GPU and camera drivers are written for.

Starting the new volume now ends in U-Boot with nothing to start: that is
expected until step 4.

### 2. A partition for air/OS [untested]

Back in macOS, list the disk:

    diskutil list disk0

Find the air/OS stub (an APFS container named air/OS) and the EFI partition
right after it (`EFI`, named "EFI - AIROS" or similar); after that comes the
free space. Note the EFI partition's identifier, such as `disk0s5`, and make
the air/OS partition right after it, here 25 GB:

    sudo diskutil addPartition disk0s5 %Linux% %noformat% 25g

(`disk0s5` is an example: use the identifier you found.) This is the same
call the Asahi installer makes for Linux partitions: a partition of the Linux
type, without a name and unformatted. `diskutil list disk0` now shows it
after the EFI partition; note its identifier, such as `disk0s6`.

**Check the identifier twice.** The next step overwrites the partition you
name, whatever it holds.

### 3. The system into the partition [untested]

Unpack `airos-apple.img.xz` (double-click it in the Finder, or
`xz -d airos-apple.img.xz` with `xz` from Homebrew): you get
`airos-apple.img`, 3 GiB. Then copy it into the new partition (the `r` in
`rdisk` makes it fast):

    sudo dd if=airos-apple.img of=/dev/rdisk0s6 bs=4m

macOS writes raw partitions this way for the Asahi installer too. The file
system grows to fill the partition at air/OS's first start **[tested]** (the
lab's partition, 37 GiB).

air/OS writes to the internal disk only inside its own partition: the one
of the BFS type, named `airOS`, or holding a BFS file system, as this one
does now. macOS, its recovery system, the EFI partitions, other systems and
the partition table itself are read-only to air/OS **[tested]** (lab iMac,
2026-12-04, natively and as a hypervisor guest: only the air/OS partition
was writable, writes to the blocks around it and to a Linux partition were
refused, reference checksums of 14 ranges elsewhere on the disk unchanged).

### 4. The loader onto the EFI partition [untested]

Mount the EFI partition of step 2 (`disk0s5` in the example) and copy the
loader to where U-Boot looks for it:

    sudo diskutil mount disk0s5
    ls /Volumes/

The partition appears under `/Volumes`, with a name starting with "EFI"
(below `<EFI>`). It holds a folder `m1n1` and a folder `vendorfw`: leave
both as they are.

    sudo mkdir -p "/Volumes/<EFI>/EFI/BOOT"
    sudo cp airos-apple-loader.efi "/Volumes/<EFI>/EFI/BOOT/BOOTAA64.EFI"
    diskutil unmount disk0s5

Only ever put the loader on **this** EFI partition, the one the installer
made for air/OS. Other systems (Fedora Asahi Remix, for one) keep their own
loader at the same place of their own EFI partition.

### 5. Start air/OS [untested]

Shut the Mac down. Press and hold the power button until "Loading startup
options" appears, choose **air/OS**, and continue. m1n1 and U-Boot start
air/OS's loader, which finds the system on its partition.

Which loader U-Boot starts: it first tries the UEFI boot entries kept on its
own EFI partition (the stub's: none), then `EFI/BOOT/BOOTAA64.EFI` on **every**
EFI partition of the internal disk in the order of the partitions, then USB
**[tested]** (the U-Boot of Fedora Asahi Remix on the lab iMac: `boot_targets`
"nvme usb", `bootcmd` "bootflow scan -b"). On a Mac with only macOS, the
stub's EFI partition is the only one, so it is air/OS's loader. If another
system installed with the Asahi installer has an EFI partition **earlier** on
the disk with its own `EFI/BOOT/BOOTAA64.EFI`, U-Boot may start that one
instead **[untested]**; then stop U-Boot's countdown with a key (a USB
keyboard on a USB-C port) and pick air/OS's loader by hand:
`bootflow scan -l`, `bootflow select <number>`, `bootflow boot`.

The first start takes longer: the file system grows into the partition, and
air/OS copies the Mac's Wi-Fi, Bluetooth, camera and light sensor files from
the EFI partition **[tested]** (natively on the lab iMac, from the ESP the
device tree names). The desktop comes up at 200 % on the iMac's panel
**[tested]**.

To make air/OS start by default, choose it in macOS under System Settings,
General, Startup Disk, or hold Control while you choose it in the startup
options **[untested]**. To go back to macOS, choose it in the startup
options.

## Install from Linux (Fedora Asahi Remix) [tested]

This is how the lab Mac was installed. It needs Fedora Asahi Remix already
installed, and free space beside it.

1. **The partition.** In Fedora, make a partition in the free space with a
   partitioning tool (`sgdisk`, `gdisk`, `fdisk`) and name it `airOS`, e.g.
   `sudo sgdisk -n 0:<first>:<last> -c 0:airOS /dev/nvme0n1` with the free
   area's first and last sector from `sudo sgdisk -p /dev/nvme0n1`. Do not
   change, move or renumber anything else. **[tested]** (the lab made
   partition 10, 37 GiB, this way; the disk has sectors of 4096 bytes)
2. **The system.**
   `xz -dc airos-apple.img.xz | sudo dd of=/dev/disk/by-partlabel/airOS bs=4M`
   **[tested]**
3. **The loader** on Fedora's EFI partition, in a folder of its own:
   `sudo mkdir -p /boot/efi/EFI/airos` and
   `sudo cp airos-apple-loader.efi /boot/efi/EFI/airos/haiku_loader.efi`.
   **[tested]** Copy the loader again with every new image: an older loader
   may not read a newer system (BOOT.md, LAB.md "The GRUB entry's loader must
   match the image").
4. **A GRUB entry**, in `/etc/grub.d/40_custom` (the UUID is that of
   Fedora's EFI partition, from `lsblk -f`), then
   `sudo grub2-mkconfig -o /boot/grub2/grub.cfg`:

        menuentry "air/OS" --id airos {
            insmod part_gpt
            insmod fat
            insmod chain
            search --no-floppy --fs-uuid --set=root <UUID of the ESP>
            chainloader /EFI/airos/haiku_loader.efi
        }

   **[tested]**
5. **Start it**: choose "air/OS" in GRUB's menu, or once from Fedora with
   `sudo grub2-reboot airos && sudo systemctl reboot`. **[tested]** A restart
   in air/OS starts the Mac again from the beginning, and GRUB then starts
   its default, Fedora **[tested]**. A shutdown switches the Mac off; it then
   needs its power button **[tested]**.

The product image (`airos-apple.img` with `airos-apple-loader.efi`) was
installed this way on the lab iMac on 2026-12-04 and started natively: the
desktop, the Mac's firmware files imported, Wi-Fi up, the partition grown,
nothing written outside it.

The lab Mac's m1n1 stage 2 is the lab's own build (Fedora's m1n1 version
with a longer wait for its USB tether); GRUB, U-Boot and the air/OS side are
Fedora's and air/OS's as described. Stock Fedora Asahi Remix is expected to
behave the same; that exact combination is **[untested]**.

## Trying it from a USB stick, without installing

U-Boot also starts `EFI/BOOT/BOOTAA64.EFI` from a USB stick's EFI partition,
so a stick can carry air/OS: an EFI partition with the loader, and a
partition with the image **[tested]** (lab iMac, the U-Boot of Fedora Asahi
Remix as a guest of m1n1's hypervisor: the stick's loader started, and air/OS
ran from the stick's partition). U-Boot can use the Thunderbolt/USB-C ports
only (not the Mac mini's USB-A ports, not the four-port iMac's two extra
ports). You need U-Boot from the UEFI environment of step 1 above, or from
Fedora Asahi Remix.

U-Boot tries USB **last** (step 5): after the UEFI boot entries of its EFI
partition and every internal EFI partition with a `BOOTAA64.EFI`.

- With the UEFI environment of step 1 and no loader on its EFI partition yet
  (before step 4), nothing comes first: U-Boot starts the stick by itself
  **[untested]**.
- With Fedora Asahi Remix, Fedora's boot entry comes first: with the stick in,
  the Mac still starts Fedora **[tested]**, natively. Starting the stick means
  stopping U-Boot's countdown with a key (a USB keyboard on a USB-C port) and
  choosing it: `bootflow scan -l` lists the choices, the stick's is the one
  with the `usb_mass_storage` device; `bootflow select <number>`, then
  `bootflow boot` **[tested]**.

From Linux, with the stick at `/dev/sdX` (everything on it is lost):

    xz -dk airos-apple.img.xz
    size=$(stat -c %s airos-apple.img)
    sudo sfdisk /dev/sdX <<EOF
    label: gpt
    start=2048, size=131072, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B, name="EFI"
    start=133120, size=$((size / 512)), type=42465331-3BA3-10F1-802A-4861696B7521, name="airOS"
    EOF
    sudo mkfs.vfat -F 32 /dev/sdX1
    sudo mount /dev/sdX1 /mnt && sudo mkdir -p /mnt/EFI/BOOT
    sudo cp airos-apple-loader.efi /mnt/EFI/BOOT/BOOTAA64.EFI && sudo umount /mnt
    sudo dd if=airos-apple.img of=/dev/sdX2 bs=4M conv=fsync

This is the layout of the stick tested on the iMac and of air/OS's automatic
tests in an emulated arm64 PC (airos-ci's smoke test). The stick's system is
writable; on the internal disk only an air/OS partition is (none of macOS's).

## Can air/OS's own Installer install it? [not yet]

Not yet. From a system started off a stick, the Installer could copy air/OS
onto a partition of the internal disk that is already air/OS's (BFS type,
named `airOS`, or holding BFS), but the two other steps cannot be done from
air/OS: making the partition, and putting the loader on the EFI partition,
are writes outside air/OS's own partitions, which the disk driver refuses on
purpose to protect macOS. They are done from macOS (steps 2 and 4) or Linux.
Plan: an air/OS entry for the Asahi installer's list of systems (its data
format takes an EFI partition's files and partition images), which would do
steps 1 to 4 in one go.

## Removing air/OS [untested]

From macOS: remove the air/OS partition and the EFI partition and stub the
Asahi installer made, then give the space back to macOS. With the
identifiers from `diskutil list disk0` (examples as above):

    sudo diskutil eraseVolume free free disk0s6
    sudo diskutil eraseVolume free free disk0s5
    sudo diskutil apfs deleteContainer <the air/OS stub's container>
    sudo diskutil apfs resizeContainer <macOS's container> 0

The Asahi Linux documentation describes removing what its installer made in
detail; air/OS's partition is one more partition to remove.

## If something goes wrong

- **The Mac starts U-Boot and stops there**: the loader is not at
  `EFI/BOOT/BOOTAA64.EFI` on the stub's own EFI partition (step 4).
- **The Mac starts another system**: an EFI partition earlier on the disk
  has its own `BOOTAA64.EFI` (step 5); choose air/OS's at U-Boot's prompt.
- **The screen says "This Mac (...) is not supported by air/OS yet"**: the
  Mac does not have an M1. After 30 seconds the loader returns to U-Boot.
- **air/OS's loader shows its boot menu and finds no system**: the image is
  not in the partition (step 3), or the loader is older than the image.
- **No Wi-Fi**: the EFI partition of the installer has the Mac's firmware
  (`vendorfw`); air/OS takes it from the EFI partition the boot came through.
  Started from Fedora's GRUB that is Fedora's EFI partition, which has it
  too.
- Reports: <https://github.com/airos-works/haiku/issues>, with the Mac's model
  and the file `\airos-loader.log`, which the loader writes onto the EFI
  partition it started from.
