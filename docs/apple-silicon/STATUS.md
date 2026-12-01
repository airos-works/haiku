# Apple Silicon: status

Machine: iMac (24-inch, M1, 2021, two ports), iMac21,2 / J457, 16 GB.
Tested 2026-12-01 with the minimum image: on a USB stick, started from memory,
and installed on the internal SSD (see [BOOT.md](BOOT.md)). Wi-Fi was tried
with the lab image, which has this Mac's own firmware files (see
[LAB.md](LAB.md)).

| Area | State | Evidence, notes |
| --- | --- | --- |
| Boot, natively (EL2) | works | syslog on the stick: EL2, physical timer, both USB controllers, user land up |
| Boot from the internal SSD, standalone | works | GRUB entry "air/OS" on the Fedora ESP chainloads `EFI/airos/haiku_loader.efi`; the loader, kernel and system come from the SSD (partition "airOS"), no USB stick and no tether. A script on the install recorded EL2, the mounted volume and a file's checksum, then restarted |
| Boot under m1n1's hypervisor (EL1) | works | serial console, kernel debugger, shell, pictures of the screen |
| CPUs | 8 of 8 | 4 Icestorm, 4 Firestorm; capacities known to the scheduler |
| Interrupts (AIC), timer, IPIs | work | `arch_int_apple_aic.cpp` |
| Serial console (Samsung-type UART) | works | kernel debugger input too; only reachable under the hypervisor |
| Display | boot frame buffer | 4480x2520, 30 bit, set up by Apple's boot loader. No mode setting, no brightness, no acceleration (DCP has no driver) |
| USB | USB 2, devices present at boot | DWC3 as xHCI; hub, 2.4 GHz keyboard/mouse receiver, mass storage. No SuperSpeed (Type-C PHY), no hot plug handling (Type-C controller) |
| Keyboard, mouse | USB | `usb_hid` loads; not yet tried by a person |
| Restart | works | watchdog |
| Power off | no | the SMC has a module now (`apple_smc`), the power off sequence is not written |
| Clock | no | RTC is behind the SMC (`apple_smc` could read it; not written); the system starts in 1970 |
| Internal SSD | works; writing is off by default | `apple_nvme` (Apple's NVMe variant, ANS, behind RTKit and the SART): APPLE SSD AP0512Q, 122138133 blocks of 4096 bytes, all 11 partitions listed. 30 ranges (start, beyond 4 GB, end of the disk, odd sizes and offsets) have Linux' SHA-256 as a hypervisor guest, 12 of them natively too. 2.2 to 2.4 GB/s at 1 MiB per read, 168 (guest) to 220 MB/s (native) at 4 KiB; Linux reads the same ranges at 2.2 GB/s and 202 MB/s. One command at a time, completions by interrupt. Clean NVMe shutdown at restart. Writing needs `writable true` in the `apple_nvme` driver settings (the lab also names the one range of blocks that may be written): tried on the lab Mac inside the air/OS partition only. 512 MiB of random data has the same SHA-256 after a restart, the file system grew into the partition, and 14 reference ranges elsewhere on the disk (macOS, the recovery system, the neighbouring partitions) hash the same in Linux before and after. Only namespace 1; no TRIM |
| PCIe | works | `apple_pcie`: both ports train (Wi-Fi/Bluetooth in 7 to 12 ms, Ethernet in 3.6 ms), natively and under the hypervisor. `listdev` has what Linux' `lspci` has: two root ports 106b:100c, 01:00.0 14e4:4425 rev 3 (BCM4378; BARs of 64 KiB and 8 MiB), 01:00.1 14e4:5f69 (its Bluetooth), 02:00.0 14e4:1682 (BCM57762; two BARs of 64 KiB). 32 MSIs (vectors 736 to 767). No INTx, no hot plug, no ASPM; M1 generation only (not t602x) |
| DMA of PCIe devices | works | through the DARTs (`apple_dart`): each function is stream 1 of its port's DART, as under Linux, and reaches only what was mapped for it. A wrong address given to the Ethernet chip on purpose was logged ("FAULT of stream 1 at device address 0x14000000, no table for the address") and nothing else happened. More than 1 GB went through the Wi-Fi chip's rings without a fault |
| System management controller | keys, GPIOs | `apple_smc`: the Wi-Fi module's power is its GPIO 13. No power off, clock, buttons or sensors yet |
| Wi-Fi | works, with the Mac's own firmware | `broadcomfmac` on the BCM4378: chip rev 3, PCIe core rev 68, firmware "wl0: May 13 2023 06:09:32 version 18.20.383.15.7.8.150 FWID 01-a880bce9" (what Linux reports), the address from the device tree. A scan lists 75 networks; joined a WPA2 network on 5 GHz (802.11ac) through wpa_supplicant, DHCP, ping 3 ms; 200 MB by FTP at 35 MB/s out (282 Mbit/s) and 41 to 45 MB/s in (330 to 360 Mbit/s), as a guest of the hypervisor. Natively (standalone from the SSD): firmware up, scan. The firmware is Apple's and in no image: a user has to bring the files of their own Mac. No importer for them yet |
| Bluetooth | no | the function is there (01:00.1); no driver for its PCIe transport |
| Ethernet | attaches; untested with a cable | `broadcom570x` on the BCM57762: rings mapped through the DART, MSI, the address from the device tree (the one Linux shows). Nothing is plugged into the lab Mac's jack (in the power adapter): Linux reports no carrier either, so no packet was sent |
| Sound | no | |
| GPU | no | software rendering |
| Camera, microphones | no | |
| CPU frequency, idle states | no | the CPUs run at the speed m1n1 set (2064 / 3204 MHz) |
| Sleep | no | |
