# Which Macs, and what works on each

air/OS was brought up on one Mac, the lab's M1 iMac with two ports (J457).
Its drivers take what differs between machines from the device tree m1n1
hands over, not from what the iMac has. This page says which Macs that
covers, what is known to work, what is only expected to, and what is
missing. Installing: [INSTALL.md](INSTALL.md).

## The chips

| Chip | Macs | air/OS |
| --- | --- | --- |
| **M1** (t8103) | Mac mini (J274), MacBook Pro 13" (J293), MacBook Air (J313), iMac 24" four ports (J456), iMac 24" two ports (J457) | runs; see the table below |
| M1 Pro, Max, Ultra (t6000, t6001, t6002) | MacBook Pro 14"/16" (2021), Mac Studio (2022) | declined by the loader |
| M2 (t8112) | MacBook Air, MacBook Pro 13", Mac mini (2022/23) | declined by the loader |
| M2 Pro, Max, Ultra (t6020-t6022), M3 and later (t8122, t603x, t8132, t604x, t814x) | | declined by the loader |

**Declined by the loader**: these chips have the second or third generation
of Apple's interrupt controller (AIC2, AIC3), for which the kernel has no
driver; without it the kernel would stop without a word (these Macs have no
console). The EFI loader checks the interrupt controller in the device tree
(`src/system/boot/platform/efi/apple_platform.h`), says on the screen which
Mac and chip it found and that it is not supported, and returns to U-Boot
after 30 seconds. Checked against the device trees of all 51 M1 to M5 Macs
of the Asahi Linux tree (`tools/apple-silicon/dtb-check.sh`).

## M1 Macs

**works**: tried on the lab's J457 (STATUS.md has the evidence).
**expected**: the same SoC block with the same device tree binding as on the
J457, the driver takes the machine's details from the device tree, and the
host tests pass on that machine's tree; not run on that machine.
**needs work**: known not to work yet. **none**: the machine does not have it.

| Hardware | J457 iMac 2 ports | J456 iMac 4 ports | J274 Mac mini | J313 MacBook Air | J293 MacBook Pro 13" |
| --- | --- | --- | --- | --- | --- |
| Start (m1n1, U-Boot, loader, kernel, AIC, 8 CPUs) | works | expected | expected | expected | expected |
| Boot frame buffer | works (4480x2520, 200 %) | expected | expected: the HDMI display connected at start, its mode; no hot plug | expected (2560x1600) | expected (2560x1600) |
| Panel brightness, DPMS (`apple_dcp`) | works | expected | none (no panel: the driver leaves the display coprocessor alone) | expected; brightness keys need the internal keyboard | expected; as the Air |
| USB on the Thunderbolt ports (DWC3, USB 3, hot plug, `apple_cd321x`) | works | expected (the two Thunderbolt ports) | expected | expected | expected |
| Other USB ports | none | **needs work**: the two USB-C ports without Thunderbolt are an ASMedia xHCI behind PCIe that needs firmware and the IOMMU; `xhci` now declines it with a syslog line | **needs work**: the two USB-A ports, an xHCI behind PCIe; declined as on the J456 | none | none |
| Internal SSD (`apple_nvme`) | works | expected | expected | expected | expected |
| Wi-Fi, Bluetooth (BCM4378, firmware from the ESP by board type) | works | expected | expected | expected | expected |
| Ethernet (BCM57762) | attaches, no cable tried | expected the same, on models with the Ethernet power adapter | expected the same | none | none |
| Clock, restart, power off, power button, sensors (SMC) | works | expected | expected | expected | expected |
| Battery, charger, lid (SMC) | none | none | none | **needs work** | **needs work** |
| Built-in keyboard, trackpad (SPI) | none | none | none | **needs work** | **needs work** |
| Keyboard backlight (PWM) | none | none | none | **needs work** | **needs work** |
| Touch Bar | none | none | none | none | **needs work** |
| Headphone jack (CS42L83) | works | expected | expected | expected | expected |
| Speakers | never | never | never | never | never |
| Microphones (AOP) | works | expected | none | expected | expected |
| Ambient light sensor (AOP) | works | expected | none | expected | expected |
| Camera (ISP) | works (IMX364, 1080p) | expected (same sensor presets in the tree) | none | **needs work**: 720p sensor of another kind; streams are expected, its calibration file is not known, so colours are uncalibrated | as the Air |
| GPU (G13G, OpenGL 4.6, Vulkan 1.4) | works | expected | expected | expected (the 7-core GPU: cores are read from the hardware) | expected |
| Video decoder (AVD) | works | expected | expected | expected | expected |
| CPU frequency, deep idle, sleep | works | expected | expected | expected (no fan: the SMC throttles) | expected |
| External displays (USB-C/Thunderbolt, DisplayPort) | **needs work** | **needs work** | **needs work** (HDMI only as started) | **needs work** | **needs work** |
| Thunderbolt (PCIe tunnels) | **needs work** | **needs work** | **needs work** | **needs work** | **needs work** |

On every M1 Mac the Asahi installer's "UEFI environment only" gives the
stub the system firmware of macOS 13.5, the one version the display
coprocessor, GPU and camera drivers know (they check `apple,firmware-compat`
and stay off for any other).

## What the drivers check, chip by chip

Each Apple driver matches the device tree's compatible strings. Where a
later chip lists an M1 block as compatible (the binding is the same), the
driver takes it; where the block differs, it declines with a syslog line
and touches nothing. Since the loader stops before the kernel on those
chips, these checks matter once someone adds the AIC2 (below).

| Driver | Matches | On later chips |
| --- | --- | --- |
| Interrupt controller (kernel) | `apple,aic` | AIC2/AIC3: the loader declines the Mac |
| `apple_dart` (IOMMU), DART bypass | `apple,t8103-dart` | `apple,t8110-dart`, `apple,t6000-dart`: "unsupported type of DART" |
| `apple_nvme` (SSD), SART | `apple,nvme-ans2`; SART `apple,t8103-sart` (v2) and `apple,t6000-sart` (v3) | M2, M1 Pro/Max: the same NVMe side, their v3 SART handled: expected |
| `apple_pcie` | `apple,pcie`, not `apple,t6020-pcie` | M2, M1 Pro/Max: taken (same registers), their DARTs refused; M2 Pro and later: left alone |
| `xhci` (DWC3) | `apple,t8103-dwc3`, which every later chip lists | expected |
| `apple_atcphy` (USB 3) | `apple,t8103-atcphy`, which the M2 and M1 Pro/Max list | expected where listed |
| `apple_cd321x` | `apple,cd321x` | ports without a connector node (MagSafe, the J456's extra ports) are reported only |
| `apple_i2c`, `apple_spmi`, pin controllers, PMGR | the generic `apple,i2c`, `apple,spmi`, `apple,pinctrl`, `apple,pmgr-pwrstate` | same binding: expected |
| `apple_smc` and its drivers | `apple,smc`, keys from the tree | expected |
| `apple_cluster` (cpufreq) | `apple,t8103-cluster-cpufreq` | M1 Pro/Max: taken (listed compatible); M2: refused (its own kind); Ultra: refused (six clusters) |
| CPU deep idle | the SoC list in `arch_cpu_idle.cpp` | M1 to M2 Ultra listed (same core register) |
| `apple_audio` (jack) | `cirrus,cs42l83` and the `apple,macaudio` links | the M2 and later have the CS42L84: no route, nothing bound |
| `apple_aop` (mics, light) | `apple,t8103-aop` | not taken |
| `apple_dcp` | `apple,dcp` with a `panel` and firmware 13.5 | other firmware: "not one this driver knows" |
| `apple_agx` (GPU) | `apple,agx-t8103` | not taken (G13X, G14 need their own init data) |
| `apple_isp`, `apple_avd` | `apple,t8103-isp`, `apple,t8103-avd` | not taken |
| `bcm4377`, `broadcomfmac` | PCI IDs; board type from the tree | other chips (BCM4387) not taken |

## Missing pieces, with estimates

Estimates are working days of one developer with the machine at hand;
nothing below can be done or checked without one.

**MacBooks (J293, J313)**

| What | How | Estimate |
| --- | --- | --- |
| Built-in keyboard and trackpad | Apple's SPI controller (`apple,spi`), the HID transport over SPI (`apple,spi-hid-transport`: its own framing, a GPIO interrupt), keyboard reports into the input server, the multi-touch trackpad's reports into a pointer and gestures | 10-15 days |
| Battery and charger | SMC keys for charge, capacity, current, voltage, cycle count, AC present (Linux' `macsmc-power`, "GPL-2.0-only OR MIT", is the reference); a power device as the ACPI battery's so the Deskbar's PowerStatus shows it; power policy on battery | 3-5 days |
| Lid | the SMC's lid notification and key, as the power button's; sleep on close in the power daemon (clamshell mode exists on PCs) | 1-2 days |
| Keyboard backlight | `apple,s5l-fpwm` PWM and the `pwm-leds` node | 1-2 days |
| Camera calibration | find which of the ESP's `isp_*.dat` files fits the 720p sensor (the driver logs the sensor's ID and runs uncalibrated without a file) | 1-2 days |
| Touch Bar (J293) | a second display pipe (MIPI DSI) and the Z2 touch controller over SPI | 15-20 days |
| Speakers | never: the amplifiers can destroy the speakers without a model of the voice coils' heat | - |

**Desktops**

| What | How | Estimate |
| --- | --- | --- |
| Mac mini USB-A, iMac J456 extra USB-C | teach `xhci` the PCI DMA interface (map its rings, contexts and buffers through the DART); the J456's ASMedia controller also needs its firmware uploaded from the ESP | 4-6 days, J456 +3 |
| External displays, HDMI hot plug | the display coprocessor's mode setting and DisplayPort alternate mode (DCP and the Type-C PHY) | 20-30 days |

**Later chips** (a first M2 boot): the AIC2 in the kernel (2-3 days, with
OpenBSD's `aplintc` as reference), the DART of the t8110 kind (3-4 days),
the PCIe variant of the M2 Pro and later, then per block: the CS42L84 jack
(3-5 days), the M2's cluster controllers (1-2 days), DockChannel for the
keyboard and trackpad of M2 laptops (5-8 days), and the GPU, display and
camera firmware interfaces of each chip (weeks each). Roughly 3-4 weeks to a
desktop on an M2 MacBook Air with USB, SSD and Wi-Fi.

## Checking without a Mac

    tools/apple-silicon/build-asahi-dtbs.sh <Asahi Linux tree> <dir>
    tools/apple-silicon/dtb-check.sh <dir> [<a Mac's live tree>]

builds the device trees of every Mac from the Asahi Linux sources and runs
the host tests that read them: what the loader starts, the jack's route, the
CPU clusters, the USB-C port controllers, the SSD's write rule. The live
tree of the lab iMac (with what m1n1 adds) is `state/ref/fedora-7.2.12.dtb`
in the lab.
