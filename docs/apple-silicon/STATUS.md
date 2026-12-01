# Apple Silicon: status

Machine: iMac (24-inch, M1, 2021, two ports), iMac21,2 / J457, 16 GB.
Tested 2026-12-01 with the minimum image on a USB stick, started from memory
(see [BOOT.md](BOOT.md)).

| Area | State | Evidence, notes |
| --- | --- | --- |
| Boot, natively (EL2) | works | syslog on the stick: EL2, physical timer, both USB controllers, user land up |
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
| Internal SSD | no | Apple's NVMe variant (ANS) needs RTKit and SART |
| Wi-Fi, Bluetooth | no | BCM4378 on PCIe; needs the PCIe host bridge and DART translation |
| Ethernet | not on this machine | the two-port iMac has none |
| Sound | no | |
| GPU | no | software rendering |
| Camera, microphones | no | |
| CPU frequency, idle states | no | the CPUs run at the speed m1n1 set (2064 / 3204 MHz) |
| Sleep | no | |
