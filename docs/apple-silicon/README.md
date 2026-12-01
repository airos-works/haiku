# air/OS on Apple Silicon

air/OS runs on Apple's M1. The work started on 2026-12-01 on an M1 iMac
(iMac21,2, "J457": 24 inch, two Thunderbolt ports, 16 GB, 500 GB); the same
SoC (T8103) is in the Mac mini, MacBook Air and 13 inch MacBook Pro of 2020.

It boots to the desktop from a USB stick or the internal SSD, natively and
as a guest of m1n1's hypervisor (writing to the SSD is switched off unless
the driver's settings say otherwise: the disk holds macOS). PCIe works, and
with it Wi-Fi, given the Mac's own firmware files (a program that fetches
them from the Mac's EFI system partition at boot is written and tested
everywhere but on a Mac; a Bluetooth driver is written and has not run). The clock, restart and
power off work, and the dense panel is drawn at 200 %. Many of the machine's
devices have no driver yet: see
[STATUS.md](STATUS.md). How the machine starts is in [BOOT.md](BOOT.md), how
the lab drives it in [LAB.md](LAB.md).

![The desktop on the M1 iMac](first-desktop.png)

## What it builds on

A Mac only starts what Apple's boot loader accepts. The Asahi Linux project
solved that with m1n1, a boot loader the Mac starts in place of a macOS
kernel, and with a port of U-Boot that provides UEFI. air/OS uses both:

- m1n1 from our fork, <https://github.com/airos-works/m1n1> (branch `airos`).
- U-Boot and the device trees as Fedora Asahi Remix ships them.
- macOS stays installed. It is the way to install m1n1, and the way back.

The drivers are written for air/OS from published sources: m1n1 (MIT),
OpenBSD's Apple drivers (ISC), U-Boot, the Linux device tree bindings and the
Asahi documentation. Two more since 2026-12-01, by the owner's decision that
published Asahi and Linux code may be a reference for this downstream work:
Linux' Bluetooth driver for these chips (`hci_bcm4377.c`, "GPL-2.0-only OR
MIT", used under MIT), which is the only description of that protocol, and
the Asahi installer's firmware packaging code (MIT) for the layout of the
vendor firmware archive.

**Nothing of this goes to the Asahi Linux project.** They do not accept work
made with AI tools (<https://asahilinux.org/llm-policy/>), and this port is
made with them. No issues, patches, traces or questions go to them; problems
are ours (<https://github.com/airos-works/haiku/issues>). Their clean-room rule
is kept: published sources and our own hardware only, no Apple binaries taken
apart, no leaked material.

## Building

In a build directory configured for arm64 whose `UserBuildConfig` includes
`tools/apple-silicon/UserBuildConfig`:

	jam -q haiku_loader.efi airos-apple-boot-archive
	jam -q @minimum-apple build

- `haiku_loader.efi`: the EFI loader, as on every arm64 UEFI machine.
- `airos-apple-boot.tgz`: the boot archive, the kernel and the modules that
  mount the boot volume.
- `airos-apple-minimum.image`: the minimum system as a bare BFS image, for a
  USB stick. A lab image unless `APPLE_LAB_IMAGE = 0` is set: it has a shell
  without a password on the serial port, and whatever else the lab's
  `APPLE_LAB_*` variables name (LAB.md lists what only a lab image may
  contain).

`tools/mkbundle.py` in the m1n1 fork glues m1n1, the device tree, U-Boot, the
loader and the boot archive into one file that the Mac starts from memory.

## Where the code is

| What | Where |
| --- | --- |
| Interrupt controller (AIC), FIQs | `src/system/kernel/arch/arm64/arch_int_apple_aic.cpp` |
| Watchdog: stop at boot, restart | `src/system/kernel/arch/arm64/arch_cpu.cpp` |
| Boot archive in the EFI loader | `src/system/boot/platform/efi/devices.cpp`, `dtb.cpp` |
| Boot archive contents | `build/jam/images/AppleBootImage` |
| Power domains (PMGR), DART bypass | `src/add-ons/kernel/drivers/common/apple/` |
| USB (DWC3 as xHCI) | `src/add-ons/kernel/busses/usb/xhci_fdt.cpp` |
| Internal SSD (ANS) | `src/add-ons/kernel/drivers/disk/apple_nvme/` |
| Coprocessors (RTKit, mailbox) | `src/add-ons/kernel/drivers/common/apple/apple_rtkit.cpp` |
| PCIe host bridge, MSIs | `src/add-ons/kernel/busses/pci/apple/` |
| IOMMU translation (DART) | `src/add-ons/kernel/drivers/common/apple/apple_dart.cpp` |
| DMA interface for drivers | `headers/os/drivers/bus/PCIDma.h`, `src/add-ons/kernel/bus_managers/pci/`, `src/libs/compat/freebsd_network/` (`malloc.cpp`, `bus_dma.cpp`) |
| Posted device memory | `src/system/kernel/arch/arm64/VMSAv8TranslationMap.cpp`, `arch_platform.cpp` |
| System management controller: GPIOs, clock, power, sensors | `src/add-ons/kernel/generic/apple_smc/` |
| Power management chip's registers (SPMI, nvmem cells) | `src/add-ons/kernel/drivers/common/apple/apple_spmi.cpp` |
| Clock and power hooks of the kernel | `headers/private/kernel/arch/arm64/arch_platform_hooks.h`, `src/system/kernel/arch/arm64/arch_real_time_clock.cpp`, `arch_cpu.cpp` |
| Panel size for the frame buffer (display scale) | `src/system/kernel/arch/arm64/arch_platform.cpp`, `src/add-ons/accelerants/framebuffer/` |
| Wi-Fi (BCM4378), Ethernet (BCM57762) | `src/add-ons/kernel/drivers/network/wlan/broadcomfmac/`, `.../ether/broadcom570x/` |
| Wi-Fi and Bluetooth firmware from the Mac's EFI system partition | `src/bin/apple_firmware_import/` (host test: `test/run.sh`), `data/launch/system` |
| Bluetooth (BCM4378's second function; not yet run) | `src/add-ons/kernel/drivers/bluetooth/pcie/bcm4377/` |
| Serial port for user land, lab shell, lab network overlay | `src/add-ons/kernel/drivers/misc/debug_serial.cpp`, `tools/apple-silicon/` |
