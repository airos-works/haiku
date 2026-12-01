# Apple Silicon: status

Machine: iMac (24-inch, M1, 2021, two ports), iMac21,2 / J457, 16 GB.
Tested 2026-12-01 with the minimum image: on a USB stick, started from memory,
and installed on the internal SSD (see [BOOT.md](BOOT.md)). Wi-Fi was tried
with the lab image, which has this Mac's own firmware files and the lab's
network (see [LAB.md](LAB.md)); started by itself from the SSD, that image
is reached over Wi-Fi.

| Area | State | Evidence, notes |
| --- | --- | --- |
| Boot, natively (EL2) | works | syslog on the stick: EL2, physical timer, both USB controllers, user land up |
| Boot from the internal SSD, standalone | works | GRUB entry "air/OS" on the Fedora ESP chainloads `EFI/airos/haiku_loader.efi`; the loader, kernel and system come from the SSD (partition "airOS"), no USB stick and no tether. The lab image joins its Wi-Fi network by itself and answers on the network 36 s after the start (`mcp_server`: commands, the syslog, screenshots): EL2, boot volume `/dev/disk/nvme/0/9` |
| Boot under m1n1's hypervisor (EL1) | works | serial console, kernel debugger, shell, pictures of the screen |
| CPUs | 8 of 8 | 4 Icestorm, 4 Firestorm; capacities known to the scheduler |
| Interrupts (AIC), timer, IPIs | work | `arch_int_apple_aic.cpp` |
| Serial console (Samsung-type UART) | works | kernel debugger input too; only reachable under the hypervisor |
| Display | boot frame buffer, drawn at 200 % | 4480x2520, 30 bit, set up by Apple's boot loader. The panel's size is in the device tree (522 x 294 mm, 218 dpi): the desktop starts at 200 % (2240x1260) unless a scale was chosen; `screenmode -d` shows "Built-in panel, 52 x 29 cm, 218 dpi". Screenshots work (`BScreen::GetBitmap()` of a 30 bit screen gives 32 bit). No mode setting, no brightness, no acceleration (DCP has no driver) |
| USB | USB 2, devices present at boot | DWC3 as xHCI; hub, 2.4 GHz keyboard/mouse receiver, mass storage. No SuperSpeed (Type-C PHY), no hot plug handling (Type-C controller) |
| Keyboard, mouse | USB | `usb_hid` loads; not yet tried by a person |
| Restart | works | through the SMC (key `MBSE`: "rest", then "phra"); the serial log of a guest ends with "apple_smc: restart". The watchdog is what is left for the kernel debugger and for a machine without the SMC module |
| Power off | works; the Mac then needs its power button | `shutdown` (SMC key `MBSE`: "offw", the power management chip's shutdown flag, "off1"): the lab's plug went from 25 W to 0.0 W within 6 s and stayed there. Cutting and restoring power does not start a Mac that was switched off this way (waited more than 3 minutes): "start up after a power failure" is for a Mac that was running. Tried once, natively |
| Clock | works | the SMC's counter (`CLKM`) plus the offset the power management chip keeps (SPMI): read when `apple_smc` loads, before the boot volume is mounted. `date +%s` gave the build server's second (NTP) as a guest and natively, and the syslog has real dates. Setting the clock writes the offset (tried: 100 s forward and back; the next boot, and Fedora, had the new time). The clock is UTC, as macOS and Linux keep it: the image says so (`RTC_time_settings`) |
| Internal SSD | works; writing is off by default | `apple_nvme` (Apple's NVMe variant, ANS, behind RTKit and the SART): APPLE SSD AP0512Q, 122138133 blocks of 4096 bytes, all 11 partitions listed. 30 ranges (start, beyond 4 GB, end of the disk, odd sizes and offsets) have Linux' SHA-256 as a hypervisor guest, 12 of them natively too. 2.2 to 2.4 GB/s at 1 MiB per read, 168 (guest) to 220 MB/s (native) at 4 KiB; Linux reads the same ranges at 2.2 GB/s and 202 MB/s. One command at a time, completions by interrupt. Clean NVMe shutdown at restart. Writing needs `writable true` in the `apple_nvme` driver settings (the lab also names the one range of blocks that may be written): tried on the lab Mac inside the air/OS partition only. 512 MiB of random data has the same SHA-256 after a restart, the file system grew into the partition, and 14 reference ranges elsewhere on the disk (macOS, the recovery system, the neighbouring partitions) hash the same in Linux before and after. Only namespace 1; no TRIM |
| PCIe | works | `apple_pcie`: both ports train (Wi-Fi/Bluetooth in 7 to 12 ms, Ethernet in 3.6 ms), natively and under the hypervisor. `listdev` has what Linux' `lspci` has: two root ports 106b:100c, 01:00.0 14e4:4425 rev 3 (BCM4378; BARs of 64 KiB and 8 MiB), 01:00.1 14e4:5f69 (its Bluetooth), 02:00.0 14e4:1682 (BCM57762; two BARs of 64 KiB). 32 MSIs (vectors 736 to 767). No INTx, no hot plug, no ASPM; M1 generation only (not t602x) |
| DMA of PCIe devices | works | through the DARTs (`apple_dart`): each function is stream 1 of its port's DART, as under Linux, and reaches only what was mapped for it. A wrong address given to the Ethernet chip on purpose was logged ("FAULT of stream 1 at device address 0x14000000, no table for the address") and nothing else happened. More than 1 GB went through the Wi-Fi chip's rings without a fault |
| System management controller | keys, GPIOs, clock, power; sensors logged | `apple_smc`: the Wi-Fi module's power is its GPIO 13; clock, restart and power off as above. The sensors the device tree lists are read once and logged when the module loads (system power 17.6 W, AC input 17.8 W / 16.5 V / 1.08 A, flash 38.6 °C; the plug measured 17 to 25 W); nothing reads them regularly. `PMVR` is listed but this Mac has no such key. No buttons, no notifications |
| Power management chip (SPMI) | the cells the SMC needs | `apple_spmi.cpp`: the registers the device tree names as nvmem cells (boot stage, boot error and panic counters, shutdown flag, clock offset), polled. The boot stage goes from 0x2f to 0x30 when the module loads, as under Linux |
| Wi-Fi | works, with the Mac's own firmware | `broadcomfmac` on the BCM4378: chip rev 3, PCIe core rev 68, firmware "wl0: May 13 2023 06:09:32 version 18.20.383.15.7.8.150 FWID 01-a880bce9" (what Linux reports), the address from the device tree. A scan lists 75 networks; joined a WPA2 network on 5 GHz (802.11ac) through wpa_supplicant, DHCP, ping 3 ms; 200 MB by FTP at 35 MB/s out (282 Mbit/s) and 41 to 45 MB/s in (330 to 360 Mbit/s), as a guest of the hypervisor. Natively (standalone from the SSD): the saved network is joined at boot without anyone's help (WPA2, DHCP; the lease is not Fedora's, which shows the network a random address where air/OS uses the module's own), and the lab works over it. The firmware is Apple's and in no image: a user has to bring the files of their own Mac. No importer for them yet (designed, see LAB.md) |
| Bluetooth | no | the function is there (01:00.1); no driver for its PCIe transport |
| Ethernet | attaches; untested with a cable | `broadcom570x` on the BCM57762: rings mapped through the DART, MSI, the address from the device tree (the one Linux shows). Nothing is plugged into the lab Mac's jack (in the power adapter): Linux reports no carrier either, so no packet was sent |
| Sound | no | |
| GPU | no | software rendering |
| Camera, microphones | no | |
| CPU frequency, idle states | no | the CPUs run at the speed m1n1 set (2064 / 3204 MHz) |
| Sleep | no | |
