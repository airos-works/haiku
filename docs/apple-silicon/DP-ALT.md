# External displays on the M1's USB-C ports (branch `apple-dpalt`)

State of 2026-12-05: everything that can be checked without a display is
written and was tried on the lab's M1 iMac (J457); no picture has been
shown, because the lab has no USB-C (or adapter plus) monitor. **Nothing of
this branch runs by default**: each part waits for a setting, and the
external display coprocessor's driver is in no image. The branch is not
merged; it waits for the day a display is plugged in (the test plan below).

## What the M1 needs

A display on a USB-C port of the M1 goes through five blocks. Which is
which on the J457 (Fedora's device tree, `state/ref/fedora-7.2.12.dts`, and
Apple's own, the ADT):

| Block | Node | What it does | air/OS before this branch |
| --- | --- | --- | --- |
| Port controller | `usb-pd@38`, `usb-pd@3f` ("apple,cd321x", I2C bus 0) | negotiates DisplayPort alternate mode with the adapter or monitor **by itself** (TI's firmware), reports it: Data Status (0x5f) bit 8, the pin assignment, HPD; the VDOs of the VESA standard in DP SID Status (0x58) | `apple_cd321x`: roles and orientation only |
| Type-C PHY | `phy@383000000`, `phy@503000000` ("apple,t8103-atcphy"; block "lpdptx" for the AUX channel) | DisplayPort on one lane (pin assignment D, USB 3 on the other) or both (C, E); the AUX channel's PHY; the DP PLL and the lanes' swing per link rate (asked for by the coprocessor during link training) | `apple_atcphy`: USB 3 only (the second lane already in "DP" mode, as the references set it up, but no AUX) |
| Display crossbar | `mux@38304c000`, `mux@50304c000` ("apple,t8103-display-crossbar") | connects a display pipe (dispext0) to the port's DisplayPort PHY | nothing |
| Second display coprocessor | `dcp@271c00000` ("apple,t8103-dcpext", **disabled**: m1n1 only enables it where it reserves its firmware, which it does not on the M1); ADT `/arm-io/dcpext` | runs DisplayPort (link training over AUX, EDID, modes) and the display pipe; RTKit endpoints 0x20 system, 0x23 disp0, 0x28 DP AV service, 0x29 AV, 0x2a DPTX port, 0x2b HDCP, 0x37 IOMFB (the numbers of Linux' `dcp-internal.h`, MIT) | `apple_dcp` drives the *built-in* panel's DCP (already running, iBoot started it) |
| Display pipe | `dispext0` (ADT; its DARTs `dart-dispext0`, iommu@271304000) | scans the frame buffer out | nothing |

Firmware: iBoot loads the external coprocessor's firmware at every boot,
whether a display is there or not, and builds its DART's table. The ADT
says where (dumped on the Mac, 2026-12-05):

	dcpext segment 0: 0x800220000 (the code, shared with the built-in DCP's), 0x601000 bytes
	dcpext segment 1: 0xbda73c000 (data), at 0xf00000000 for the coprocessor, 0x300000 bytes
	dcpext segment 2: 0xbd973c000 (heap), at 0xf00300000, 0x1000000 bytes
	dart-dcpext l2-tt-0: 0xbffeb4000: device address 0 -> the data, 0x300000 -> the heap

All three lie above the RAM the device tree gives the system (it ends at
0xbd7908000), so nothing in air/OS overwrites them. The DART translates the
low 32 bits of the coprocessor's addresses ("truncate-dvas"), as for the
built-in DCP, whose table has the same layout. Nothing of Apple's is in the
tree or the image: the driver reads it from memory at boot.

## What the branch adds

1. **`apple_cd321x`, `dp_alt_mode true`** (its settings file): the Data
   Status register's DisplayPort part is decoded (connection, pin assignment
   A to F by TI's encoding, source or sink, HPD level and IRQ, Thunderbolt,
   USB4), and when the alternate mode was entered the DP SID Status
   register is read and its VDOs decoded (`cd321x_port.cpp`, host test
   `test/run.sh`): logged at the start and on every change of those bits,
   and told to the USB controller with the role (`USB_PORT_ROLE_DP_USB3`,
   `_DP_ALL`, `_DP_HPD` in `usb_role_switch.h`).
2. **`apple_atcphy`: `ATCPHY_MODE_USB3_DP` and `ATCPHY_MODE_DP`**: the AUX
   channel's PHY powered and set up, the DP transmitter's clocks, the
   crossbar fields of a four-lane DisplayPort (Linux' `atc.c` under its
   BSD-2-Clause option); `CheckDP()` reads every field back and compares.
   Host test: `drivers/common/apple/test/run.sh` (both modes, both
   orientations, the AUX channel back to sleep with the PHY, the PIPE mux
   only moved in a mode with USB 3).
3. **`xhci`, `apple_dp_alt true`**: when the port controller reported the
   alternate mode, the PHY is set up in the DP mode instead of plain USB 3,
   and read back (`CheckDP()` into the syslog).
4. **`apple_dcpext`** (`drivers/graphics/apple_dcpext`, a lab driver,
   `enable true` in its settings): reads the ADT (m1n1's "adt" region of
   `/reserved-memory`; `drivers/common/apple/apple_adt.cpp`, host test
   `test/adt_run.sh`), checks that iBoot's table maps the firmware's data
   where the coprocessor expects it, powers the coprocessor's domain, sets
   up its DART with that table (`AppleDart::InstallTable()`), starts the
   coprocessor's CPU and RTKit (hello, endpoint list, power states), logs
   the endpoints and the firmware's own log for two seconds, then puts it to
   sleep and powers it off. `crossbar_test true` also selects dispext0 for
   the back-left port's DP PHY on its crossbar, reads the registers back and
   disconnects it again. `/dev/misc/apple_dcpext` reads what happened.

## What was seen on the M1 iMac (2026-12-05)

Natively, an image of the branch (master 68b5464223 and these commits), the
lab's USB-C hub in the back-left port (Genesys USB 2 hub, keyboard, mouse,
card reader, a USB 3 stick, and Apple's "USB Type-C Digital AV Adapter"
function, nothing on its HDMI socket). Settings: `apple_cd321x`
`dp_alt_mode true`; `xhci` `apple_dp_alt true`, `apple_usb3_initial true`.
The log: `run/dpalt/syslog-20261205.txt` in the lab.

- **The port controller had entered DisplayPort alternate mode by itself**:
  `usb-pd@3f (USB-C Back-left): at the start: DisplayPort alternate mode,
  pin assignment D (two lanes, USB 3 on the others), we are its source;
  HPD low (no display); DP SID: mode status 0x3, partner status 0x1a
  (connected UFP_D, enabled, prefers USB too, HPD low), configure 0x806
  (the partner as UFP_D, pins D, signalling 1), partner capabilities 0xc05
  (UFP_D capable, ... as UFP_D CD, plug)`. The tether port (back-right,
  the Pi): `no DisplayPort connection`. (The image printed the
  capabilities' pin fields the other way round, "DFP_D", for a plug; fixed
  after, `test/run.sh` has the adapter's VDOs.)
- **The PHY in USB 3 + DisplayPort**: `DisplayPort check (USB 3 +
  DisplayPort, not flipped): lane mode 0x489, crossbar 0x110, misc 0x1, tx
  dp ctrl0 0xe49d, pll common 0x1830630, rx pmafsm 0x53600000/0x53600001;
  aux control 0x2c3, ...: every field as written`. USB 3 went on beside it:
  the stick came up at SuperSpeed on the root port and read 400 MiB at
  82.8 MB/s; keyboard, mouse, hub, card reader as before.
- **The external display coprocessor was already running**: iBoot starts
  it on this Mac although no display is attached, with its DART set up and
  locked ("translating", the table at 0xbffeb4000 that the ADT names). The
  driver (loaded by hand, `enable true`) found the table mapping the
  firmware's data as expected, adopted the DART (a window for buffers at
  0x80000000), and RTKit answered: `protocol version 12`, `handshake done
  in 4 ms: firmware and main CPU "on"; endpoints 0x1 0x2 0x3 0x4 0x8 0xa
  0x20 0x21 0x22 0x23 0x24 0x25 0x26 0x27 0x28 0x29 0x2a 0x2b 0x2c 0x37`
  (system, the DPTX port 0x2a, the AV ones, IOMFB 0x37). The first version
  then put it to sleep and powered it off; it now leaves a running
  coprocessor running (quiesced), as `apple_dcp` does.
- **Started from stopped**: after that, a second run found its CPU stopped,
  started it and got the same handshake in 4 ms, then put it to sleep. So
  the firmware starts cold from what iBoot loaded. (The DART stayed locked
  and translating through the power domain's off: `InstallTable()`, for a
  DART iBoot did not set up, has not been needed on this Mac.)
- **The crossbar** of the back-left port took dispext0 for its DP PHY and
  read back as written (mux 0, ATC enable 0x100, dispext enable 0x1, the
  FIFO and output clock enables); disconnected again, every field returned
  except the ATC enable bit 8, which stayed set (also 1 ms later, and was
  still set when the next run found it). Linux' driver writes the same; why
  the bit stays is open. USB 3 on the port worked after it (82.8 MB/s).
- Nothing changed on screen and nothing failed; the built-in panel's DCP
  was not touched.

## Test plan, for the day a display is plugged in

Needed: a USB-C monitor, or a USB-C to HDMI/DisplayPort adapter and a
monitor. The lab's USB-C hub on the back-left port already has Apple's
"USB Type-C Digital AV Adapter" function: with an HDMI monitor on it, it is
a pin assignment D connection (USB 3 and two DisplayPort lanes; seen with
HPD low, 2026-12-05).

1. **Image of the branch**, settings: `apple_cd321x`: `dp_alt_mode true`;
   `xhci`: `apple_dp_alt true`, `apple_usb3_initial true`; `apple_dcpext`:
   `enable true`, `crossbar_test true` (the driver into
   `/boot/system/non-packaged/add-ons/kernel/drivers/bin`, a link in
   `dev/misc`; `ls /dev/misc` loads it). Boot without the monitor's cable
   in. Pass: what was seen above.
2. **Plug the monitor's cable into the adapter** (the adapter stays in).
   `lab.sh alog 'apple_cd321x|xhci|atcphy'`: a "changed" line with "HPD high
   (a display)", the partner's status VDO with "HPD high". Nothing else
   happens yet (no driver acts on HPD): that is the moment the next piece
   of work starts from.
3. **The next piece, to write then** (estimate below): on HPD high,
   `apple_dcpext` starts its RTKit (as now), starts the endpoints 0x20,
   0x2a (DPTX port), 0x28/0x29, 0x37; the crossbar connects dispext0 to the
   port's PHY; the DPTX port endpoint's "connect" with the PHY's AUX; the
   coprocessor trains the link, asking the PHY for link rates and swing
   (`atcphy_dp_configure()` of `atc.c`: PLL per rate, not written yet); EDID
   and modes come through IOMFB as for the built-in panel (`apple_dcp`'s
   `dcp_iomfb.cpp`); a frame buffer mapped through `dart-dispext0` and
   swapped in. Pass: a picture, `screenmode` lists the monitor's modes.
4. Unplug and plug again; flip the plug; the monitor in sleep (HPD low with
   the cable in); 4K60 (pin D gives two lanes: HBR2 x2 is 4K30, 4K60 needs
   pin C/E, a monitor whose USB-C port takes DisplayPort on all lanes).
5. Audio over DisplayPort (AV endpoint): later.

## Estimates for what remains

| Piece | Work |
| --- | --- |
| DP PLL and lane configuration per link rate in `apple_atcphy` (`atc.c` under BSD-2) | 2-3 days, host test included |
| `apple_dcpext`: AFK/EPIC endpoints (shared code exists: `apple_afk.cpp`), DPTX port service (connect, link config callbacks to the PHY), crossbar driver, HPD from `apple_cd321x` | 1-1.5 weeks |
| IOMFB on the external coprocessor: modes, EDID, swaps of a second frame buffer; `apple_dcp`'s code made per-instance | 1 week |
| The second screen in app_server (accelerant for a second head, as on the X399's multi-monitor work), hot plug | 1 week |
| First picture with a monitor at the Mac, debugging the unknowns (the coprocessor's boot arguments, power sequencing of dispext0, link training traces from Linux under m1n1's hypervisor for comparison) | 1-2 weeks |
| **Total to a picture and hot plug** | **4-6 weeks**, of which at least the last 1-2 with a monitor at the Mac |

## Thunderbolt and PCIe tunnelling (assessment only)

The M1's ports have Apple's own USB4/Thunderbolt 3 host routers:
`cio@381ac0000`, `cio@501ac0000` ("apple,t8103-usb4-acio": "rc" and "sram"
blocks, a mailbox, a reset controller, three power domains, a DART of their
own) with an NHI below each (`nhi@f00000`, "apple,t8103-usb4-nhi": the ring
registers of a USB4 host interface plus a "pdf" block, 32 interrupts, the
router's DROM in the device tree). Linux on this Mac binds them
("381ac0000.cio rc", `fedora-hw.txt`), the Asahi feature table lists the
PCIe and DP adapters as work in progress.

air/OS has a native USB4 connection manager (`busses/usb/usb4`, master
a23bcf3a9c, verified on the Framework 13's AMD NHIs with a TB4 dock): Nhi,
Router (with the TB3 link controller), Tunnel, Domain. **Most of it could be
reused**: the router configuration space, path and hop setup, tunnel
discovery and creation are the same protocol on Apple's host router, which
speaks USB4 to the device side. What does not fit yet:

- the Nhi class is a PCI driver (BARs, MSI-X): it needs an FDT front end
  (MMIO "nhi" block, 32 interrupt lines, rings through the ACIO's DART);
- Apple's host router needs its own bring-up before any of that: the ACIO
  block's power domains, reset and mailbox, and the ATC PHY in USB4/TB mode
  (`ATCPHY_MODE_USB4`/`TBT`: lane modes, crossbar protocol 0/1, the PIPE
  mux in USB4 state; in `atc.c` under BSD-2);
- PCIe tunnelling ends at a PCIe root port of the ACIO, not at a PCI bridge
  the PCI bus manager already knows: `busses/pci/apple` would need the
  ACIO's port as a second host bridge with hot plug (its DART stream per
  device);
- DP tunnelling meets the dcpext work above.

Estimate: 2 weeks for the host router's bring-up and an FDT Nhi to the
point of reading the first router's config space (testable without a
device), 2-3 weeks more for a PCIe tunnel to a device (a TB3/USB4 dock or
NVMe enclosure at the Mac), 1-2 weeks for USB 3 tunnelling and hot plug:
**5-7 weeks**, the second half with a device at the Mac. Its value on an
iMac is a dock or fast external storage.
