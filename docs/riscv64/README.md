# air/OS on RISC-V (riscv64)

Status on 2026-11-30: the tree builds for riscv64 and boots to the desktop in
QEMU. It has **not been run on any RISC-V board** from this tree. CI builds an
SD card image, `airos-riscv64.img`, and smoke-tests it in QEMU; it is not
published until it has been tried on hardware.

## Where the support comes from

- **Haiku upstream**: the riscv64 kernel, EFI loader and user land.
- **Beacon-OS** ([spacemonkeyboom/Beacon-OS](https://github.com/spacemonkeyboom/Beacon-OS),
  `main` at d07ebb5030, 2026-11-27), a Haiku distribution that runs on the
  StarFive JH7110 boards (Orange Pi RV, VisionFive 2, VisionFive 2 Lite). Its
  RISC-V work was brought over on 2026-11-30:
  - the riscv64 kernel fixes it took from X547's tree (seven commits, with
    their author);
  - its own kernel and EFI loader changes: spurious page faults, kernel
    mappings with the accessed and dirty bits set, the DesignWare UART, the
    device tree's reserved memory, CPUs without S-mode, the JH7110's frame
    buffer;
  - its JH7110 drivers: PCIe (`busses/pci/starfive`), the USB 3 glue
    (`busses/usb/cdns3_jh7110`), SD/MMC/SDIO (`busses/mmc/dw_mmc`), Ethernet
    (`drivers/network/ether/dwmac`), audio (`drivers/audio/pwmdac_jh7110`).
    They contain Linux- and U-Boot-derived code and are GPL-2.0 (each has a
    `THIRD_PARTY.md`);
  - its SD image tweaks for the JH7110 boards' vendor U-Boot;
  - fixes that are not RISC-V specific (package_daemon's first boot
    processing, launch_daemon's network availability, a stuck HID key).
- **This fork**: Allwinner D1 support (below), `sunxi_mmc` for the D1, the
  boot chain and image tools in `tools/riscv64`.

Not taken from Beacon-OS: its name, logos, wallpapers, sounds and other
branding; its trace output and display diagnostics; its own SDIO bus and its
`broadcomfullmac` and `aic8800` Wi-Fi drivers with their firmware (this tree
has `mmc_sdio`, `broadcomfmac` and `aic8800wifi`); its xHCI changes for the
VL805 (this tree's xHCI driver runs the Raspberry Pi 4's VL805); its
WebPositive, Qt and Rust work (packages and notes, not part of the tree's
build); and the DC8200 register sequence it replays from the vendor U-Boot
in the EFI loader, which is GPL-2.0+ code in an MIT binary.

Consequences for the JH7110 boards, none of which was tried from this tree:
the display may stay dark after the boot loader (the left-out register
replay), and Wi-Fi needs `broadcomfmac` (Orange Pi RV, AP6256) and an SDIO
attachment of `aic8800wifi` (VisionFive 2 Lite) tried on `dw_mmc`, which
implements this tree's SDIO interface but has only been compiled.

## Building

A cross compiler: `configure --cross-tools-source <buildtools>
--build-cross-tools riscv64`. Then:

```
jam -q @minimum-mmc          # haiku-mmc.image, a small test image
jam -q @airos-riscv64        # with tools/airos/ci/UserBuildConfig: the desktop
                             # image CI builds, haiku-airos-riscv64.mmc
tools/riscv64/build-sd-image.sh haiku-airos-riscv64.mmc airos-riscv64.img
```

`build-sd-image.sh` puts the ClockworkPi R-01's boot chain ahead of the first
partition; it builds that with `tools/riscv64/d1/build-u-boot.sh`, which needs
a `riscv64-linux-gnu` cross compiler, OpenSBI's `fw_dynamic.bin` and SWIG
(CI unpacks pinned Ubuntu packages: airos-ci `sdk/build-riscv64-host.sh`).

The image:

| Where | What |
|---|---|
| 8 KiB | the R-01's boot chain: U-Boot SPL, OpenSBI, U-Boot (Allwinner D1 only) |
| partition 1, from 4 MiB | EFI system partition: `EFI/BOOT/BOOTRISCV64.EFI` (Haiku's loader), `uEnv.txt` for the Orange Pi RV's U-Boot |
| partition 2 | the BFS volume |
| partition 3 | `vf2_uEnv.txt` for the StarFive SDK U-Boot (VisionFive 2) |

## QEMU

```
tools/riscv64/qemu-run.sh airos-riscv64.img                   # generic CPU
tools/riscv64/qemu-run.sh airos-riscv64.img -cpu thead-c906   # the D1's CPU
```

One CPU and 1 GiB by default, as the R-01. OpenSBI is QEMU's, U-Boot
(`qemu-riscv64_smode`) the UEFI firmware. `DISPLAY_OPT=gtk` shows the screen
(virtio-gpu). QEMU has no Allwinner D1 machine, and its C906 lacks the memory
attribute extension, so QEMU says nothing about the R-01 beyond the generic
kernel and the loader's CPU check.

### Checking early kernel settings

The loader reads `home/config/settings/kernel/drivers/kernel` on the BFS
volume before starting the kernel. When testing a new setting, update the
EFI loader on partition 1 as well as the kernel on partition 2. Older
RISC-V loaders skipped this directory.

To check [#692](https://github.com/airos-works/haiku/issues/692) in a
disposable image, add `free_page_tables true` to that file. Boot with
`CPUS=4 MEMORY=4096 SERIAL=serial.log tools/riscv64/qemu-run.sh airos-riscv64.img`
and look for `free empty page tables` in the kernel log. Repeat without the
line and check that the message is absent. The option remains off by default
pending tests on physical CPUs.

## ClockworkPi uConsole and DevTerm R-01 (Allwinner D1)

The R-01 core module: one T-Head C906 (RV64IMAFDCVU, 1 GHz; its vector
extension is the 0.7.1 draft, which air/OS does not use), 1 GiB RAM, no GPU,
AP6256 Wi-Fi/Bluetooth on SDIO, AXP228 PMIC.

**Nothing below has run on the board.** What is in place:

- **Boot chain** (`tools/riscv64/d1`): mainline U-Boot has no D1 support, so
  it is Samuel Holland's `d1-wip` tree at a pinned commit, its
  `devterm_r_01_defconfig` with a device tree for the uConsole
  (`sun20i-d1-uconsole-r01.dts` over Linux' `sun20i-d1-clockworkpi-v3.14.dts`).
  That tree adds the core local interrupt controller node: without it OpenSBI
  has no timer and `sbi_set_timer()` does nothing, and Haiku's timer is SBI's.
  U-Boot offers UEFI and hands its own device tree to the loader.
- **T-Head memory attributes**: the C906 has no Svpbmt. U-Boot's SPL enables
  T-Head's extension (MAEE), after which page table entries need attribute
  bits in bits 59 to 63, or RAM is not cached. The loader detects this (SBI
  vendor, architecture and implementation ID, then `th.sxstatus`) and loader
  and kernel set the bits: RAM cacheable, device registers strongly ordered,
  write-combining memory not cached.
- **Interrupt controller**: the D1's PLIC (`thead,c900-plic`).
- **Console**: UART0 (PB8/PB9, 115200 8N1), a DesignWare UART, as the firmware
  left it. Ctrl+] on it enters the kernel debugger.
- **SD card**: `sunxi_mmc` drives the D1's controllers (its clock controller
  and the C906's cache instructions for the DMA buffer).

What is missing, in the order a first test will meet it:

1. **A way to see it boot.** U-Boot has no display driver for this board and
   air/OS has none either (the uConsole's 720x1280 DSI panel needs the D1's
   display engine, TCON, DSI and D-PHY, the panel's initialisation and its
   backlight), so there is no frame buffer: the screen stays dark and
   app_server has nothing to draw on. The serial console is the only output.
   Where UART0 comes out on the uConsole's board was not established.
2. **Input**: the keyboard and trackball are USB devices. EHCI and OHCI have a
   device tree attachment (`ehci_fdt.cpp`), which is ARM64 only so far: the
   D1's controllers need their clocks, resets and PHY brought up, and DMA
   memory that is not cached.
3. **Network**: Wi-Fi is the AP6256 on the second SD/MMC controller;
   `sunxi_mmc` has no SDIO transfers yet, and the module's supplies come from
   the PMIC, for which there is no driver.
4. **Power**: no AXP228 driver (battery, power key, shutdown).

A first test therefore is: write `airos-riscv64.img` to a card, attach a
3.3 V serial adapter to UART0, and read how far U-Boot, the loader and the
kernel get. Expected with everything right: U-Boot's SPL and banner, "Welcome
to the Haiku boot loader!", "T-Head C9xx CPU, memory attribute extension
enabled", the kernel's messages, `sunxi_mmc: SMHC0 ...`, the boot volume
mounted, and then the user land starting without a screen.

## Known issues

- Beacon-OS reports that the JPEG translator crashes on riscv64
  (`JPEGTranslator::Decompress`; Tracker died with a JPEG desktop
  background) and ships BMP wallpapers for that reason. Not looked into
  here; the image's own desktop background is drawn correctly in QEMU.
- Beacon-OS' notes on its boards (`docs/beacon/FINDINGS.md` in its
  repository) list more that applies to the JH7110 drivers taken from it:
  no 50 MHz SDIO on `dw_mmc` without sample-phase tuning, the VisionFive 2
  Lite's SDIO card interrupt (it polls), and a restart that hangs.

## Other boards

- **StarFive JH7110** (Orange Pi RV, VisionFive 2, VisionFive 2 Lite): see
  above; the drivers are Beacon-OS', which runs on these boards.
- **SiFive HiFive Unmatched, QEMU virt**: as upstream Haiku.
