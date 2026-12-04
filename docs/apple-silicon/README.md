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

![The full air/OS desktop on the M1 iMac](full-desktop.png)

## What it builds on

A Mac only starts what Apple's boot loader accepts. The Asahi Linux project
solved that with m1n1, a boot loader the Mac starts in place of a macOS
kernel, and with a port of U-Boot that provides UEFI. air/OS uses both:

- m1n1 from our fork, <https://github.com/airos-works/m1n1> (branch `airos`).
- U-Boot and the device trees as Fedora Asahi Remix ships them.
- macOS stays installed. It is the way to install m1n1, and the way back.

The drivers are written for air/OS from published sources: m1n1 (MIT),
OpenBSD's Apple drivers (ISC), U-Boot, the Linux device tree bindings and the
Asahi documentation. Where Linux drivers were read to understand how the
hardware behaves (the port controllers' status fields, why a USB controller
has to start over for a new connection), nothing of them was copied. Two more since 2026-12-01, by the owner's decision that
published Asahi and Linux code may be a reference for this downstream work:
Linux' Bluetooth driver for these chips (`hci_bcm4377.c`, "GPL-2.0-only OR
MIT", used under MIT), which is the only description of that protocol, and
the Asahi installer's firmware packaging code (MIT) for the layout of the
vendor firmware archive. m1n1 is used as our fork's `airos` branch has it:
every file there is MIT. Upstream m1n1 was relicensed to GPL-2.0 on
2026-09-30 (commit ce2b8a43); nothing from after that is used. Since 2026-12-02 also Linux' `macsmc.c` and
`macsmc-input.c` (both "GPL-2.0-only OR MIT", used under MIT) for the
system management controller's notifications. The headphone codec's
driver is written from the CS42L42 data sheet and m1n1's recording
experiment (MIT); Linux' audio drivers (GPL) were read for the order the
hardware wants, nothing of them copied.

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
	jam -q @apple-airos build

- `haiku_loader.efi`: the EFI loader, as on every arm64 UEFI machine.
- `airos-apple-boot.tgz`: the boot archive, the kernel and the modules that
  mount the boot volume.
- `airos-apple-minimum.image` (`@minimum-apple`): the minimum system as a
  bare BFS image, for a USB stick; 600 MiB.
- `airos-apple.image` (`@apple-airos`): the full air/OS desktop, as the
  other arm64 machines have it; 3 GiB, of which 1.6 GiB are used. See below.

Both images are bare BFS images with blocks of 4 KiB (the sector size of a
Mac's SSD) that grow into the partition they are copied to. A build
directory that names none of the lab's `APPLE_LAB_*` variables builds the
product image, the one airos-ci publishes for anyone (target `apple`,
`airos-apple.img.xz` with `airos-apple-loader.efi`; how to install it:
[INSTALL.md](INSTALL.md)). One that names any of them builds a lab image:
a shell without a password on the serial port, and whatever else those
variables name (LAB.md lists what only a lab image may contain). Which
Macs it is for, and what works on each: [MACHINES.md](MACHINES.md).

`tools/mkbundle.py` in the m1n1 fork glues m1n1, the device tree, U-Boot, the
loader and the boot archive into one file that the Mac starts from memory.

### The full image

`@apple-airos` is the regular image definition (71 applications, 25
preference panels, the demos) with what air/OS's arm64 release images add
to it, from the same inputs: Summit and its engine, the owner's
applications, Mail, the Office, Media and Developer sets, OpenSSH, git,
nano, Python, Node.js, wpa_supplicant, FFmpeg, the picture libraries of the
translators, FreeType, HarfBuzz and the Noto fonts, the firmware packages of
other vendors' Wi-Fi and Bluetooth adapters, `haiku_devel` and binutils:
115 packages. `tools/apple-silicon/UserBuildConfig` includes
`tools/airos/ci/UserBuildConfig` for it, and the build directory's
`UserBuildConfig` names the inputs the way airos-ci does for its own
images (its `images/build-image.sh` stages them; a copy of the staged
directories serves):

	HAIKU_ARM64_ZSTD_PACKAGES_DIR = <inputs>/zstd ;
	HAIKU_PACKAGE_DEFAULT_COMPRESSION = zstd ;
	AIROS_CI_PACKAGES = <inputs>/packages ;
	AIROS_CI_FONTS = <inputs>/fonts ;
	HAIKU_ARM64_FREETYPE_PACKAGES_DIR = <inputs>/freetype ;
	HAIKU_ARM64_LIBPNG_PACKAGES_DIR = <inputs>/libpng ;
	HAIKU_ARM64_IMAGE_LIBRARIES_DIR = <inputs>/imagelibs ;
	HAIKU_ARM64_OPENSSL_PACKAGE = <inputs>/packages/airos_openssl-<version>-arm64.hpkg ;
	HAIKU_ARM64_FFMPEG_PACKAGES_DIR = <inputs>/ffmpeg ;
	AIROS_CI_FLUIDLITE = <airos-ci's deps>/arm64/boot/system ;
	AIROS_CI_LIBS = <inputs>/libs ;
	AIROS_CI_EGL = <inputs>/egl ;
	AIROS_CI_DEMOS = <inputs>/demos ;
	AIROS_CI_ADDONS = <inputs>/add-ons ;
	# OpenGL on the M1's GPU (below): Mesa asahi, as airos-ci built it
	AIROS_CI_APPLE_AGX = <inputs>/apple-agx ;
	include <tree>/tools/apple-silicon/UserBuildConfig ;

These change what the `haiku` package is built against (FreeType, OpenSSL,
zstd), so the full image has a build directory of its own, apart from the
minimum image's. The loader and the boot archive for a boot from memory come
from the same directory as the image they start.

What the other arm64 images have and this one leaves out:

- **Every GPU driver's user land and firmware** (`AIROS_CI_FIRMWARE`,
  `AIROS_CI_ADRENO`: the Mali and Adreno firmware, Turnip and zink for the
  Adreno) and the ROCK 5's drivers and settings. OpenGL is there and
  drawn by the CPU: libglvnd and the Mesa library of the arm64 images,
  which falls back to its software rasterizer where it finds no GPU
  (GLTeapot runs that way where there is no GPU). The M1's GPU has its
  own Mesa, the asahi driver on `apple_agx`: an EGL vendor in the image
  (`libEGL_mesa_asahi.so.0`, `05_mesa_asahi.json`) that libglvnd asks
  first and that offers a display only where the GPU's device answers;
  with the driver off (`enable false`), the image's Mesa draws as before.
  airos-ci builds it (`deps/build-gl.sh`, from airos-works/mesa branch
  `airos-25.3.6-asahi`, with the host's `asahi_clc`) and stages it as
  `image-inputs/arm64/apple-agx`; the full image needs it
  (`AIROS_CI_APPLE_AGX`). `APPLE_AGX_MESA` names another directory with
  the same two files instead (`tools/apple-silicon/mesa/build.sh`'s
  `out/apple-image`, for a Mesa under work), or `none`.
- **The ROCK 5's hardware video decoder** inside the FFmpeg package, hidden
  by `/boot/system/settings/packages` as on the Raspberry Pi: video is
  decoded by the CPU.
- **GLInfo**, which the release images carry in their payload package.
- **The release identity** (`airos_release`, `airos_payload`): no update
  feed is published for these machines, so System Updater has nothing to
  offer and the image keeps Haiku's own repository entry.
- **Apple's Wi-Fi and Bluetooth firmware**, as in every image:
  `apple_firmware_import` fetches a Mac's own at boot (a lab image carries
  the lab Mac's).

`tools/apple-silicon/qemu-image-test.sh` boots either image in an arm64
QEMU (it adds the EFI system partition a Mac does not need): what was seen
there is in [STATUS.md](STATUS.md).

## Where the code is

| What | Where |
| --- | --- |
| Interrupt controller (AIC), FIQs | `src/system/kernel/arch/arm64/arch_int_apple_aic.cpp` |
| Watchdog: stop at boot, restart, the kernel's hardware watchdog (arm, pet, disarm) | `src/system/kernel/arch/arm64/arch_cpu.cpp` |
| Restart safety net (watchdog armed through a restart, hang report) | `src/system/kernel/hardware_watchdog.cpp`, `shutdown.cpp`, `src/servers/registrar/ShutdownProcess.cpp` |
| Boot archive in the EFI loader | `src/system/boot/platform/efi/devices.cpp`, `dtb.cpp` |
| Boot archive contents | `build/jam/images/AppleBootImage` |
| Power domains (PMGR), DART bypass | `src/add-ons/kernel/drivers/common/apple/` |
| USB (DWC3 as xHCI) | `src/add-ons/kernel/busses/usb/xhci_fdt.cpp` |
| USB 3: the Thunderbolt ports' Type-C PHY (SuperSpeed; off by default) | `src/add-ons/kernel/drivers/common/apple/apple_atcphy.cpp`, `apple_atcphy_fdt.cpp` (host test: `test/run.sh`), `xhci_fdt.cpp` (`apple_port_start()`) |
| USB Type-C port controllers, hot plug (not yet run) | `src/add-ons/kernel/drivers/power/apple_cd321x/` (host test: `test/run.sh`), `headers/private/drivers/usb_role_switch.h`, `xhci_fdt.cpp`, `XHCI::PlatformConnected()` |
| CPU frequency scaling | `src/add-ons/kernel/power/cpufreq/apple_cluster/` (host test: `test/run.sh`) |
| CPU idle: deep WFI of idle cores | `src/system/kernel/arch/arm64/arch_cpu_idle.cpp`, `arch_cpu_suspend.S` (`arm64_apple_deep_wfi()`), `arch_timer.cpp` |
| Pin interrupts of the SoC's pin controllers | `src/add-ons/kernel/drivers/common/apple/apple_soc.cpp` |
| Internal SSD (ANS); its TRIM not yet run | `src/add-ons/kernel/drivers/disk/apple_nvme/` (host test of the trim checks: `test/run.sh`) |
| Coprocessors (RTKit, mailbox) | `src/add-ons/kernel/drivers/common/apple/apple_rtkit.cpp` |
| PCIe host bridge, MSIs | `src/add-ons/kernel/busses/pci/apple/` |
| IOMMU translation (DART) | `src/add-ons/kernel/drivers/common/apple/apple_dart.cpp` |
| DMA interface for drivers | `headers/os/drivers/bus/PCIDma.h`, `src/add-ons/kernel/bus_managers/pci/`, `src/libs/compat/freebsd_network/` (`malloc.cpp`, `bus_dma.cpp`) |
| Posted device memory | `src/system/kernel/arch/arm64/VMSAv8TranslationMap.cpp`, `arch_platform.cpp` |
| System management controller: GPIOs, clock, power, sensors, notifications | `src/add-ons/kernel/generic/apple_smc/` |
| Sensors of the controller: temperatures for AirTop and the like, power, voltage, current, fan (not yet run) | `src/add-ons/kernel/drivers/power/apple_smc_sensors/` |
| Sleep (suspend to idle): the arm64 half, the SMC's wake interrupt, sleep on request | `src/system/kernel/arch/arm64/arch_s2idle.cpp` (`headers/private/kernel/arch/arm64/arch_suspend.h`, the hooks in `arch_platform_hooks.h`), `src/add-ons/kernel/generic/apple_smc/` (`smc_sleep_*`), `src/servers/power/power_policy.cpp` (`SleepOnRequest()`), `src/bin/systemsleep.cpp`, the Deskbar's Shutdown menu |
| Power button (the controller's notifications; not yet run) | `src/add-ons/kernel/drivers/power/apple_smc_button/`, `src/servers/power/power_button_monitor.cpp` |
| Headphone jack: I2S (MCA), its clock (NCO), audio DMA (ADMAC), the CS42L83 codec (not yet run; never the speakers) | `src/add-ons/kernel/drivers/audio/apple/` (host test: `test/run.sh`) |
| I2C controllers (not yet run) | `src/add-ons/kernel/busses/i2c/apple/`; devices from the device tree: `src/add-ons/kernel/bus_managers/i2c/`, `headers/private/i2c/i2c.h` |
| Power management chip's registers (SPMI, nvmem cells) | `src/add-ons/kernel/drivers/common/apple/apple_spmi.cpp` |
| Clock and power hooks of the kernel | `headers/private/kernel/arch/arm64/arch_platform_hooks.h`, `src/system/kernel/arch/arm64/arch_real_time_clock.cpp`, `arch_cpu.cpp` |
| Panel size for the frame buffer (display scale) | `src/system/kernel/arch/arm64/arch_platform.cpp`, `src/add-ons/accelerants/framebuffer/` |
| The always-on processor (AOP): a module shared by its services; the built-in microphones (its audio service and DMA) and the ambient light sensor | `src/add-ons/kernel/generic/apple_aop/` (`drivers/common/apple/apple_aop_module.h`); the drivers that publish them: `src/add-ons/kernel/drivers/audio/apple_aop/`, `.../drivers/sensor/apple_aop_als/` |
| AFK rings and EPIC on RTKit endpoints | `src/add-ons/kernel/drivers/common/apple/apple_afk.cpp` |
| GPU (AGX G13G, firmware 13.5): firmware start, init data, page tables, work submission, the asahi UAPI for Mesa (on by default; OpenGL 4.6 and ES 3.2 through Mesa's asahi driver, which airos-ci builds from airos-works/mesa `airos-25.3.6-asahi` for the full image: GLTeapot and Summit on the GPU, straight into the screen) | `src/add-ons/kernel/drivers/graphics/apple_agx/` (render and compute: `agx_render.cpp`; the UAPI: `agx_uapi.cpp`; host test: `test/run.sh`, `test/fwcompare.py`; `headers/private/graphics/apple_agx/` (`apple_agx_haiku.h`, `asahi_drm.h`, `drm.h`), `src/bin/agx_tool`; the Linux-side capture for its kernel test: `tools/apple-silicon/agx-capture`); Mesa's asahi driver for air/OS (the patch and a trial build; the image's copy is airos-ci's `deps/build-gl.sh`) and the GL test `agxgl`: `tools/apple-silicon/mesa/`; a started coprocessor's RTKit: `apple_rtkit.cpp` (`BootStarted()`); reserved memory: `src/system/boot/platform/efi/dtb.cpp` (`dtb_get_apple_reserved_memory()`) |
| Backlight of the built-in panel (display coprocessor, IOMFB; off by default) | `src/add-ons/kernel/drivers/graphics/apple_dcp/`, `headers/private/graphics/common/panel_control.h`, `src/add-ons/accelerants/framebuffer/panel.cpp`; DARTs adopted from the boot loader: `apple_dart.cpp` (`AdoptStream()`) |
| Built-in camera: the image signal processor (ISP), its firmware's channels and commands; frames as NV12 | `src/add-ons/kernel/drivers/video/apple_isp/` (`headers/private/drivers/apple_isp.h`; test: `src/bin/isp_grab`); DARTs sharing one table, scattered mappings: `apple_dart.cpp` (`MirrorStream()`, `MapPages()`); power domains switched off again: `apple_soc.cpp` (`apple_pmgr_power_off_index()`) |
| Video decoder (AVD): H.264 (8 and 10 bit, 4:2:0 and 4:2:2), HEVC Main and Main 10, VP9 profiles 0 and 2 without Apple's firmware, the pipes' instruction words built in user land, an IOMMU address space per program; on by default | `src/add-ons/kernel/drivers/video/apple_avd/` (`headers/private/drivers/apple_avd.h`), `src/add-ons/media/plugins/apple_avd/` (the Media Kit add-on `00_apple_avd`; the H.264, HEVC and VP9 parsers are sunxi_cedar's); test: `src/bin/avd_decode` |
| CPU performance counters: cycles and instructions per thread, team and CPU (Apple's PMU) | `src/system/kernel/cpu_counters.cpp` (`headers/private/kernel/cpu_counters.h`, `headers/private/system/cpu_counters_defs.h`), `src/system/kernel/arch/arm64/arch_cpu_counters_apple.cpp`; tool: `src/bin/pmcstat` |
| The camera in the Media Kit ("Built-in camera") | `src/add-ons/media/media-add-ons/usb_webcam/addons/apple_isp/`, `CamRoster::AddPlatformCameras()` |
| Wi-Fi (BCM4378), Ethernet (BCM57762) | `src/add-ons/kernel/drivers/network/wlan/broadcomfmac/`, `.../ether/broadcom570x/` |
| Wi-Fi and Bluetooth firmware, the light sensor's and the camera's calibration, from the Mac's EFI system partition | `src/bin/apple_firmware_import/` (host test: `test/run.sh`), `data/launch/system` |
| Bluetooth (BCM4378's second function; not yet run) | `src/add-ons/kernel/drivers/bluetooth/pcie/bcm4377/` |
| Serial port for user land, lab shell, lab network overlay | `src/add-ons/kernel/drivers/misc/debug_serial.cpp`, `tools/apple-silicon/` |
| Image profiles (`minimum-apple`, `apple-airos`), QEMU check | `tools/apple-silicon/UserBuildConfig`, `tools/apple-silicon/qemu-image-test.sh`, `tools/airos/ci/UserBuildConfig` |
