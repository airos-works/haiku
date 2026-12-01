# Apple Silicon: status

Machine: iMac (24-inch, M1, 2021, two ports), iMac21,2 / J457, 16 GB.
Tested 2026-12-01 with the minimum image: on a USB stick, started from memory,
and installed on the internal SSD (see [BOOT.md](BOOT.md)).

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
| Power off | no | needs the SMC |
| Clock | no | RTC is behind the SMC; the system starts in 1970 |
| Internal SSD | works; writing is off by default | `apple_nvme` (Apple's NVMe variant, ANS, behind RTKit and the SART): APPLE SSD AP0512Q, 122138133 blocks of 4096 bytes, all 11 partitions listed. 30 ranges (start, beyond 4 GB, end of the disk, odd sizes and offsets) have Linux' SHA-256 as a hypervisor guest, 12 of them natively too. 2.2 to 2.4 GB/s at 1 MiB per read, 168 (guest) to 220 MB/s (native) at 4 KiB; Linux reads the same ranges at 2.2 GB/s and 202 MB/s. One command at a time, completions by interrupt. Clean NVMe shutdown at restart. Writing needs `writable true` in the `apple_nvme` driver settings (the lab also names the one range of blocks that may be written): tried on the lab Mac inside the air/OS partition only. 512 MiB of random data has the same SHA-256 after a restart, the file system grew into the partition, and 14 reference ranges elsewhere on the disk (macOS, the recovery system, the neighbouring partitions) hash the same in Linux before and after. Only namespace 1; no TRIM |
| Wi-Fi, Bluetooth | no | BCM4378 on PCIe; needs the PCIe host bridge and DART translation |
| Ethernet | no | BCM57762 on PCIe (the jack is in the optional power adapter); needs the PCIe host bridge |
| Sound | no | |
| GPU | no | software rendering |
| Camera, microphones | no | |
| CPU frequency, idle states | no | the CPUs run at the speed m1n1 set (2064 / 3204 MHz) |
| Sleep | no | |
