# How an Apple Silicon Mac starts air/OS

## The chain

	Apple boot ROM, iBoot        signed by Apple, untouched
	m1n1 stage 1                 installed once from macOS recovery as the
	                             "kernel" of a small macOS stub volume
	m1n1 stage 2                 a file on the EFI system partition
	                             (m1n1/boot.bin), replaceable from the OS
	U-Boot                       a payload of stage 2; provides UEFI
	haiku_loader.efi             the EFI loader of every arm64 UEFI machine
	kernel_arm64

m1n1 does what only Apple-specific code can: it reads Apple's device tree,
brings the CPUs, clocks, the display and the USB 2 PHYs into a known state,
starts the secondary CPUs and parks them, and hands a flattened device tree to
its payload. U-Boot adds UEFI: memory map, the frame buffer as GOP, block
devices (NVMe, USB), and the device tree as a configuration table.

The kernel enters at EL2: these CPUs have HCR_EL2.E2H fixed at 1, so the
loader's VHE path is the only one, and the kernel runs at EL2 as it does on
other VHE machines. As a guest of m1n1's hypervisor it runs at EL1.

## Booting from memory

Until air/OS has drivers for a Mac's storage, and for the lab's quick loop,
nothing is read from a disk before the kernel runs. m1n1 carries two more
payloads (airos-works/m1n1, `tools/mkbundle.py`):

- `m1n1_efi_app`: the EFI loader. m1n1 copies it to an aligned block and makes
  it U-Boot's boot command (`bootefi <address>:<size> $fdtcontroladdr`).
- `m1n1_initramfs`: the boot archive (`airos-apple-boot.tgz`). m1n1 puts its
  place in the device tree, `/chosen` `linux,initrd-start` and `-end`, and
  reserves the memory.

The EFI loader looks for that property. With it, the archive is the first boot
device: a memory disk mounted with tarfs, as on the Raspberry Pi. The kernel
is told it was "booted from an image" and looks at every disk for a BFS volume
with a system on it.

The bundle (m1n1, the device tree, U-Boot, the loader, the archive) is one
file. It can be

- sent over USB to a m1n1 in proxy mode and started (`chainload.py -r`),
- run as a guest of m1n1's hypervisor (`run_guest.py -r`), which gives a
  serial console and a way to look into the machine,
- or installed as stage 2.

## Booting from the internal SSD

The installed system needs none of that. The lab Mac has a GPT partition
"airOS" (the BFS type) in the free space between the other systems, and the
image copied into it. The image's file system has blocks of 4 KiB, the size
of the disk's sectors, and is "growable": it takes the whole partition at the
first boot.

U-Boot starts the EFI boot manager of the EFI system partition it is paired
with, here Fedora's GRUB. A menu entry there chainloads the air/OS loader:

	menuentry "air/OS" --id airos {
		insmod part_gpt
		insmod fat
		insmod chain
		search --no-floppy --fs-uuid --set=root <UUID of the ESP>
		chainloader /EFI/airos/haiku_loader.efi
	}

The loader prefers the disk it came from, finds the BFS partition and loads
the kernel and `apple_nvme` from it. `sudo grub2-reboot airos` in Fedora picks
the entry for the next start only.

Without driver settings (`home/config/settings/kernel/drivers/apple_nvme`
on the boot volume) the driver writes only air/OS's own partitions: it reads
the partition table at start and allows the partitions of the BFS type,
named `airOS` or holding a BFS file system, never one of Apple's types or an
EFI system partition, and nothing at all when the table is not one to
believe (`gpt_policy.h`). `writable false` keeps the disk read-only;
`writable true` writes anywhere, or in the lab only from `write_first_block`
to `write_last_block`, the partition's blocks.

## What the kernel finds, and does about it

- **No GIC.** Device interrupts come through Apple's AIC and raise IRQ. The
  timers and the inter-processor interrupts raise FIQ, and nothing says which
  source it was: the handler asks each. Vector 32 + n is AIC input n, the way
  the FDT bus manager decodes the three-cell specifiers.
- **No PSCI.** The CPUs were started by m1n1 and wait in a spin table, which
  the loader already knew. Restart and power off are the system management
  controller's: its module gives the kernel both as "platform hooks"
  (`arch_platform_hooks.h`). The watchdog running out restarts the machine
  too, which is what the kernel debugger uses.
- **Idle cores power down in "deep WFI"**, not through PSCI: a core's own
  register `CYC_OVRD` (S3_5_C15_C5_0) sets what WFI does, mode 3 (bits 24
  and 25) powers the core down, m1n1 leaves mode 2 (clock stopped). The
  kernel sets 3 around the WFI of an idle core and puts the value back
  after (`arm64_apple_deep_wfi()`).
- **The watchdog is running.** U-Boot arms it with 60 seconds and leaves it.
  The kernel stops it early in the boot.
- **All memory is above 4 GB** (it starts at 0x8_0000_0000). A request for
  memory below 4 GB can never be met, so nothing may insist on one.
- **Every device sits behind an IOMMU (DART) with 16 KiB pages**, while the
  kernel's pages are 4 KiB. The DARTs of the USB controllers can be bypassed,
  and are. Those of PCIe and the display cannot.
- **U-Boot switches devices off when it leaves**, the USB controllers among
  them. A driver powers its device up through the power manager (PMGR).
- **The SSD is a coprocessor that has to be started.** Apple's controller
  (ANS) speaks NVMe, but it is a firmware on RTKit behind a mailbox, and the
  boot loaders stop and reset it when they leave. The driver (`apple_nvme`)
  powers it, starts its CPU, goes through RTKit's handshake (version 12; the
  firmware asks for buffers for its log, its crash report and its statistics,
  which have to be entered in an address filter, the SART), and waits for a
  status register to say the NVMe side is ready. From there it is NVMe 1.1
  with three changes: a command goes into the queue slot of its tag (no ring),
  every command is described a second time for the controller's IOMMU, and
  tags are shared by the admin and the I/O queue. The disk is read-only
  unless the driver settings say otherwise.
- **PCIe is half set up.** m1n1 switches the bridge on and takes its ports
  out of reset, but trains no link, and nobody gives the root ports bus
  numbers or windows. `apple_pcie` does: reference clock, PERST#, link
  training, bus numbers, a quarter of each address range per port. The 32
  MSIs are inputs of the interrupt controller, one vector each.
- **PCI device memory needs another kind of mapping** than the SoC's
  registers: posted writes (Device-nGnRE) where those need non-posted ones
  (nGnRnE). The kernel maps the bridge's windows that way; they are known
  from the device tree before any driver comes.
- **The DARTs of the PCIe ports cannot be bypassed.** A device sees only
  what was mapped for it, at addresses the DART hands out (16 KiB pages, a
  1 GiB window from 64 MiB on). Drivers go through the PCI bus manager's DMA
  module (`bus/PCIDma.h`); the compatibility layer for FreeBSD's and
  OpenBSD's network drivers maps every DMA allocation, which on arm64 covers
  the packet buffers too.
- **The Wi-Fi module has no power** when the boot loaders leave: its switch
  is a GPIO of the system management controller. `apple_smc` wakes that
  controller's RTKit and sets it (key `gP0d`); the bridge driver asks for it
  before it trains port 0, so `apple_smc` is a boot module.
- **The frame buffer has 10 bits per channel** (x2r10g10b10), 4480x2520 on the
  iMac. Loader, kernel console, frame buffer driver and app_server take it.
- **The frame buffer has no EDID**, so nothing says how large a pixel is,
  and the iMac's are small (218 per inch). The device tree does: the
  "simple-framebuffer" node names its panel, and the panel node has
  "width-mm" and "height-mm". The kernel passes them on as a boot item, the
  frame buffer driver and its accelerant as the monitor's size, and the
  app_server starts such a display at 200 %, as it does a 4K monitor whose
  EDID says the same. Nothing in that is Apple's: any device tree with a
  panel node gets it.
- **The clock is a counter and an offset.** The system management controller
  counts (key "CLKM": 48 bits at 32768 Hz, not settable); the power management
  chip keeps the offset that makes a time of it, with the other bytes that
  outlive a power cut. That chip is on an SPMI bus of its own, and the device
  tree names each of its registers as an "nvmem cell". `apple_smc` reads both
  when it loads (the PCIe bridge loads it before the boot volume is mounted;
  the kernel does otherwise) and sets the system time. The clock keeps UTC.

## Things that were not obvious

- **SuperSpeed is the Type-C PHY's, and the boot loaders leave it off.** The
  kernel finds the PHY's core block powered down and clamped (power control
  0x4), the DWC3 core's PIPE interface on the "dummy PHY" (mux 0x22) and
  only the USB 2 side running (m1n1's `usb_phy_bringup()`): a USB 3 stick
  works, at high speed. The DWC3 core's reset is a register of the PHY
  (`resets = <&phy>` in the core's node: the pipehandler's `AON_GEN`), not
  the power manager's.
- **Linux on this Mac, traced** (Fedora as a guest of m1n1's hypervisor with
  `proxyclient/hv/trace_atc.py`): the port controller had entered
  DisplayPort alternate mode for the lab's USB-C AV adapter (Data Status
  0x573, bit 8), so Linux set the PHY up as "USB 3 + DisplayPort", plug
  flipped: USB 3 on lane 1, the crossbar 0x11 with the lane swap. Plain USB 3
  is the same lane set up without the AUX channel, which is what air/OS
  does. The three Apple registers behind the DWC3 core's (0xcd38, 0xcd3c,
  0xcd40) were written with 0x0f800f80, 0x0fc00fc0 and timers 0x14/0x0a/0x10:
  known from our own hardware that way, not only from a GPL file.
- The adapter passes the SuperSpeed lanes straight to its USB-A socket and
  has a USB 2 hub (Genesys 05e3:0608) for the rest: at high speed the stick
  is behind that hub, at SuperSpeed directly on the root port's USB 3 half.
- The hardware sets status bits of the PHY's `CFG0` and `SLEEP_CTRL` in
  answer to each power override, which the next read-modify-write carries
  along; the USB 2 PHY's `USBCTL` shows bit 8 by itself.
- **A SuperSpeed boot stick lost the race for the boot volume.** The search
  for it takes what the first scan finds, and the first scan found only the
  internal SSD's air/OS partition: its driver is quicker than a SuperSpeed
  link plus the hub's next look (a second). Read-only there (no `apple_nvme`
  settings in the archive), that partition needs `write_overlay`, which the
  archive lacks: "could not mount boot device!". At high speed the stick
  had always been first. The attach now waits for the SuperSpeed link (it
  trains within the hub's first look) and explores again.
- **The archive's drivers see the archive's settings.** The loader reads
  driver settings from its boot volume, which for a start from memory is
  the boot archive: xhci (a boot module from the archive) never sees
  `/boot/home/config/settings/kernel/drivers/xhci` of the system it mounts.
  `APPLE_LAB_XHCI_SETTINGS` puts a lab's file into both.
- With the plug's orientation wrong the SuperSpeed link fails training
  ("Inactive") and the device falls back to high speed; the hub then warm
  resets the dead port every 10 to 20 seconds.
- At SuperSpeed the stick reads 70 to 82 MB/s, natively and as a guest of
  the hypervisor alike, where Linux reads 138 MB/s: the DWC3's DMA is not
  coherent, and the xHCI driver passes such a controller's data through
  uncached bounce buffers that the CPU copies afterwards.

- **Bluetooth: no reset of its function alone.** Wi-Fi (01:00.0) and
  Bluetooth (01:00.1) are one chip. Linux' Bluetooth driver resets its
  function (FLR) at probe and works, because the Wi-Fi driver attaches right
  after and resets the whole chip. In air/OS Wi-Fi is up long before
  Bluetooth is opened; after an FLR of 01:00.1 the chip answered every read
  of its BAR2 with a target abort (status bit 11 of the function, an L2C
  error, a synchronous external abort in the kernel), with the Wi-Fi driver
  present or not and wherever the BAR was placed. Without the FLR the boot
  ROM is at stage 0 anyway: the host bridge resets the whole chip with
  PERST# when it brings the link up. `function_reset true` in the `bcm4377`
  settings brings the reset back.

- The loader died with a data abort while scanning the internal disk. The
  disk has two small extra NVMe namespaces without a partition table; they
  failed to mount, and the code that then dropped them wrote through a NULL
  pointer (a list link used for two lists). On x86 firmware that write goes
  unnoticed. Fixed for every boot platform.
- A USB cable that only charges looks like a working connection on the Mac
  (the port sees power) and like nothing at all on the other end.
- m1n1's developer window (stage 1 waits 5 seconds for a host on USB) needs
  verbose boot and SIP disabled on the boot volume. The lab's stage 2 always
  waits, which can be installed from the running OS.
- Under the hypervisor, FIQs arrive for which no source asks any more (the
  hypervisor latches a timer FIQ, the kernel reprograms the timer meanwhile).
  They are counted, not reported. Natively there are none.
- Memory does not survive a restart: Apple's boot loader clears it. There is
  no "previous syslog" to recover from memory.
- The SSD's address filter (SART) has five entries in use before any driver
  comes (0 to 3 and 5, one with flags 0xea instead of 0xff): Apple's boot
  loader's. A driver may only take free ones, and may only clear its own.
- The SSD controller's DMA is coherent with the CPU caches: no cache
  maintenance, checked with reads through one reused bounce buffer against
  Linux' checksums. (The USB controllers' is treated as not coherent.)
- The controller's one interrupt (AIC input 590, level) stays up while a
  completion queue has entries that were not taken: the handler takes them
  itself, there is nothing to mask. Every command completed by interrupt,
  under the hypervisor and natively.
- The disk has 122138133 blocks, which is no multiple of 1 MiB. A `read()`
  across the end has to return what is left; refusing it loses the last 21
  blocks for everyone who reads in megabytes. Found by comparing with Linux.
- The controller's `CC` register already holds the queue entry sizes
  (0x460000) when the firmware comes up, and the largest transfer is 1 MiB
  (MDTS 8). There are three namespaces; 2 and 3 are small (3 MiB, 128 MiB),
  without partitions, and not ours to use.
- A restart is a reset of the whole machine, so the kernel's shutdown hook
  tells the SSD first: queues deleted, NVMe shutdown, RTKit to sleep, CPU
  stopped, device reset. The firmware logs it ("NVMe shutdown start", "saveCtx
  1 took 73 ms"), and the disk's count of unsafe shutdowns stayed where it
  was over the restarts that went this way.
- The hypervisor shell of m1n1 has an `exec` of its own (it assembles its
  argument). Python's is `builtins.exec`.
- U-Boot does not touch PCIe on this Mac: the kernel finds the ports as
  m1n1 left them, link status 0xa9000208 (port 0, its device without power)
  and 0xa9000000 (port 2), links untrained, BARs unassigned. (The driver
  would leave a link alone that is up already; that path never ran.)
- With the bridge's windows mapped for posted writes, the first BAR access
  worked. What the other kind of mapping does there was not tried.
- A port whose device has no power does not answer configuration requests
  at all. The bridge driver answers for it (all ones), and for every
  function that cannot be there.
- The SMC's GPIO value is `0x01000000 | level` (as OpenBSD writes it), not
  the `0x00800001` m1n1 uses for its display GPIOs. The firmware brings its
  own log and crash buffers; nothing has to be mapped for it.
- Apple's Wi-Fi firmware starts without a "macaddr" in its NVRAM, changes
  50000 words of its own image, and never reports that it is up. The
  address is in the device tree, not in the NVRAM file.
- The NVRAM file of a module is picked by what its OTP says (here module
  RASP, vendor u, version 6.5): `...santorini-RASP-u.txt`. The device tree
  also names an antenna ("X3"); none of the 276 Wi-Fi files in this Mac's
  vendor firmware has one in its name.
- The firmware file has no RAM size in its header (the place holds
  0xfafafafa): the size comes from the chip's memory banks, 0x1ce000 at
  0x352000.
- The PCI bus manager numbers buses as it finds them. With nothing behind
  port 0, the Ethernet chip's bus 2 was "bus 1" to drivers: whatever names a
  device to the hardware or the device tree (the DART's stream, the
  requester ID, a node's `reg`) needs the hardware's number, which the DMA
  module gives.
- The Ethernet chip has no address of its own (it reads 00:10:18:00:00:00)
  and the Wi-Fi chip none either: both are in the device tree.
- A legacy driver in the boot archive is started before the boot volume is
  mounted, where a network driver cannot start (no network stack). It is
  now tried once more afterwards.
- A boot module the bridge driver needs has to be in the system package's
  list of boot modules too, not only in the boot archive: the first
  standalone boot had no Wi-Fi because `apple_smc` was not ("Search for
  generic/apple_smc/v1 failed").
- Power off is three steps: the warning ("offw" to the SMC key "MBSE"), the
  shutdown flag in the power management chip, then "off1". Without the flag
  "off1" restarts the machine. A Mac that was switched off this way stays off
  when power is cut and restored: only one that was running starts again.
- The power management chip also has the stage the boot reached and two
  counters of failed boots, for Apple's boot loader. Linux and OpenBSD clear
  the counters and set the stage to "kernel started" (0x30; m1n1 leaves
  0x2f); `apple_smc` does the same, and sets 0 before a restart or power off.
- The kernel writes the time it has just read back to the hardware clock, in
  whole seconds. Written as a new offset, the clock would lose half a second
  at every boot: a clock that is right to the second is left alone.
- The Time preferences take the hardware clock for local time unless told
  otherwise. On these machines it is UTC, and one offset shared with macOS
  and Linux: images get `RTC_time_settings` saying so
  (`tools/apple-silicon/UserBuildConfig`).
- A screen of 10 bits per channel is `B_RGB30`, which no bitmap code
  converts: screenshots failed with "Invalid Argument". The app_server now
  reads its 32 bit drawing buffer for them, and `BScreen::GetBitmap()` makes
  a 32 bit bitmap.
- The SMC lists a sensor in the device tree that this Mac does not have
  (`PMVR`): a missing key is normal.

### Idle cores (deep WFI)

What the published sources (m1n1's `deep_wfi()` and `experiments/wfi.py`,
OpenBSD's `aplcpu_deep_wfi`, Linux' `cpuidle-apple.c`) say and what this
Mac showed (2026-12-02):

- **The deep state loses the general purpose and the FP/SIMD registers**
  and keeps the system registers ("architectural retention"): every core
  came back from its first deep WFI with the two canaries the routine
  leaves in x17 and d0 changed, natively and as a guest, and nearly every
  deep WFI after that the same. So the routine keeps x18 to x30, d8 to d15,
  FPCR and FPSR on the stack (Linux has its CPU PM notifiers save the FP
  state; OpenBSD saves no FP registers). The kernel's FP state is safe
  otherwise: an exception saves all of it in the frame, a thread switch
  d8 to d15.
- **m1n1's chicken bits survive**: HID5 (set by m1n1 on both kinds of core)
  read the same before and after the first deep WFI of each core, natively
  (the open question of `remaining-hardware.md` 17). `CYC_OVRD` itself was
  0x2000000 (WFI mode 2) on every core.
- **The timer and the AIC wake the core** (Linux does not mark the timer
  as stopped either): nothing has to be due later, unlike the PSCI state of
  the ROCK 5. Device interrupts routed to a core in deep WFI wake it too, so
  CPU 0 and the cores with device interrupts take the state like the others.
- **Natively there are no wake-ups without an interrupt** (Linux loops on
  `ISR_EL1` for them, and so does the routine). Under m1n1's hypervisor
  there are about a thousand a second for each core, the hypervisor's tick,
  which it handles at EL2 before the guest sees anything.
- **It works as a guest of the hypervisor.** The plan expected it not to;
  m1n1's hypervisor passes the guest's writes of `CYC_OVRD` through (it only
  refuses "WFI retention off" and the FIQ mode bits) and does not trap WFI,
  so the guest's cores do power down (the registers come back lost).
- **The exit costs about 10 us**, the latency Linux states: a 2 ms timer
  thread was woken 18 instead of 7 us late. Linux' governor uses the state
  only for idle periods expected to last 10 ms; air/OS from 1 ms, OpenBSD
  from 30 us. Power at a 2 ms period was the same for 0, 100 and 1000 us.
- **What it saves** at the idle desktop is half a watt (19.7 to 19.2 W of
  the whole Mac at 140 nits, about what Linux saves with it: 20.25 to
  19.62 W). With one core busy it is 3 W (26.0 to 23.1 W): the busy core's
  cluster runs at a high P-state, and its idle cores were kept at that
  voltage.

### The GPU (AGX)

- **The GPU's reserved memory was free memory.** U-Boot gives every
  /reserved-memory node without "no-map" to the EFI memory map as boot
  services data, which the kernel took as RAM: m1n1's three init data
  blobs (hw-cal-a, hw-cal-b, globals), the UAT's page tables, TTBs and
  handoff page (which the GPU's firmware uses as its own) and Apple's
  device tree were in the page allocator's free lists (the driver's probe
  found 104 of 104 pages free). The EFI loader now removes an Apple
  Mac's reserved ranges from the RAM it reports; nothing changes on other
  boards.
- **The firmware has to run before RTKit comes up.** Its CPU is started
  first, so that it answers the handoff page (its magic came back after
  1 ms); it then says hello by itself and, after the endpoint list, waits
  for the main CPU's "on". RTKit's usual start (an "init" before the
  hello, then waiting for the coprocessor's "on") got no power state from
  it: `AppleRTKit::BootStarted()` sends the "on" with the answer to the
  list, as m1n1 does.
- **Buffer addresses in RTKit messages have 44 bits.** The GPU's are in
  the UAT's kernel half (0xffffffae00000000): sent whole, their upper bits
  ran into the message's type and size and the firmware stopped. Linux
  masks them.
- **The kernel half of the UAT is empty when the kernel comes** (all
  eight top entries zero, TTB slot 0 zero, handoff magic zero): the
  firmware's own mappings appear only once it runs. The driver's range
  (0xffffffa000000000 on) gets a table of its own.
- **m1n1's blobs and the device tree disagree on the base P-state.** The
  Linux tree says 3 (`apple,perf-base-pstate`); m1n1 takes Apple's
  `gpu-perf-base-pstate`, which the iMac does not have, and uses 1. The
  driver (like Linux) uses the tree's: its HwDataA and HwDataB differ
  from m1n1's in the five fields computed from it (Linux' "Hwdata A
  first mismatch: 68, B: 4056"); built with 1 they are byte for byte
  m1n1's. Globals is m1n1's byte for byte once "fault_control" is 0xb,
  the Rust driver's default.
- **A boot module's device half can come from another file.** A
  device-manager driver in the boot archive keeps its driver module
  loaded, but its device module was loaded at the first open, after the
  boot volume was mounted, from the system's (older) copy of the file:
  its code ran on an object of the archive's. The driver now holds its
  own device module.
- **A render is two work queues and two pipes** (2026-12-03, milestone 2).
  The fragment queue gets a barrier (wait for the vertex queue's stamp)
  and the fragment command, the vertex queue the tiler heap's descriptor
  (once per buffer slot) and the vertex command; each queue's ring is
  announced on the pipe of its type and priority (2, Mesa's "medium") and
  that pipe's doorbell rung, the fragment side first. The firmware writes
  each queue's stamp (+0x100 a job) and rings the RX doorbell (message
  0x42 on endpoint 0x20, which milestone 1 never saw) with an event "flag"
  naming the stamps' slots.
- **Linux 7.2.12 and the Rust driver at 201be96 differ in one field**:
  `flush_stamps` of a job's meta data (and the micro sequence's copy,
  m1n1's `unk_24`/`unk_584`) is 0 in what Fedora's kernel sent, 1 in the
  newer source for the last render of a submission. air/OS sends 1; both
  render.
- **A command reading an unmapped address does not fault, it times
  out.** With the fault control Linux and macOS use (`fault_control`
  0xb in Globals), the GPU reads zeros there: a vertex stream at an
  unmapped address hung, and about 6 s later the firmware sent a timeout
  event and halted. The fault register then had the address (`info >> 30
  << 6`), the VM slot and "read, unmapped"; setting `halted` 0 and
  `resume` 1 let it go on, and it finished that job's stamps itself.
- **The hypervisor's tracer and the SoC watchdog.** U-Boot starts the
  watchdog (60 s) and Linux keeps it fed from a timer; a Fedora guest
  slowed down by the GPU tracer let it bite (the Mac restarted 25 s after
  systemd's services, twice). The lab's tracer script hooks the
  watchdog's registers so that the guest cannot start it.

### The display coprocessor (DCP)

- **The picture is the coprocessor's**, and m1n1 leaves it running: it
  power cycles the panel, sets the mode and the boot frame buffer as layer
  0 through the boot loader's own endpoint, then puts RTKit to "quiesced".
  A driver wakes it from there (INIT, hello, the endpoint map) in 3 ms and
  must put it back at restart (`apple_dcp`'s shutdown hook). It is never
  reset and never put to RTKit's "sleep": nobody knows what that does to
  the built-in panel's picture.
- **Brightness is three fields of a swap**, not a register: a swap that
  changes no layer (`swap_enabled` 0) and carries the backlight's DAC
  value changes only the backlight. The display pipe's layer registers
  (0x230050054 and 0x230051018) hold the boot frame buffer's device address
  (0x13f4000) before the driver starts, after its start and after every
  swap and "backlight off": read through the hypervisor.
- **Both DARTs of the display are locked** by Apple's boot loader and
  translate with its tables (the plan expected the display's to be only
  translating). The tables lie in "no-map" memory, outside the kernel's
  map of physical memory: `vm_memcpy_from_physical()` faults there, a
  mapping of their own works. The coprocessor's stream 0 had 6 of 2048
  first level entries in use, the display DART's "piodma" stream 4 one;
  0xf0000000 to 0xfbffffff was free in both, and is where `apple_dcp` maps.
- **The firmware brings its crash log and its oslog buffer** (at device
  addresses 0xf00267000 and 0xf0025f000: the bits above 32 are not the
  DART's) and asks for its syslog and I/O report buffers. Our addresses go
  to it without those bits, as Linux sends them.
- **The endpoint's shared memory message needs its flag** (4 in bits 4 to
  7). m1n1's Python model leaves it out; the firmware then answers with a
  message 0x140 and never says it is initialized.
- **A call is sent with room for its output**, used or not: A374
  (`vi_set_temperature_hint`) sent without its four bytes crashed the
  firmware at once (its crash report arrived, the start stopped; a
  restart brought everything back).
- **D411 asks for register ranges 5 and 6** after the five of the node:
  the power manager's bandwidth scratch and doorbell
  (`apple,bw-scratch`/`-doorbell` name the index). Without them the
  firmware logs "Couldn't map PMP Scratch registers" and runs with its
  real-time bandwidth "DISABLED"; with them its log matches Linux' line for
  line ("Using Legacy, scratch 23b738014", "Doorbell 23bc3c000, bit 2").
- **The mode is already set**: `set_digital_out_mode` (colour 1, timing
  2, the panel's only mode) returns 0x8000000b on this firmware, under
  Linux too, and nothing changes.
- **The level after a start is always 140 nits** (published as property
  15 in nits times "Brightness_Scale", 65536), whatever air/OS had set
  before the restart: Apple's boot loader or m1n1 sets it. The firmware
  does not publish a new level after a swap. The app_server applies the
  stored level once the driver is up.
- **"Backlight off" costs what the dimmest level costs** (12.9 to 13.3 W for the
  whole Mac against 13.2 W at 4 nits, 20 W at 140): Linux' "off" is no
  different (12.4 W against 12.2 W at 2 nits).

### The always-on processor (AOP) and the microphones

- **The three microphones are the AOP's.** They are PDM parts on the
  always-on processor, a coprocessor whose RTKit firmware Apple's boot
  loader has loaded but not started: its CPU is stopped when the kernel
  comes. Nothing in the SoC's I2S controllers reaches them. The AOP
  decimates them itself and pushes the samples into an audio DMA
  controller of its own (`dma-controller@24a980000`, channel 1), which the
  main CPU runs: three channels of 32 bit floats at 48 kHz, interleaved.
- **Before its CPU runs**, four of the firmware's boot arguments (a list of
  four-character keys in the AOP's own memory, at the offset its register
  0x22c names) are set as Linux sets them for the t8103: `EC0p` 0x20000,
  `nCal` 0, `alig` 128, `AOPt` 1. On the lab Mac they were 0, 1, 0, 0.
- **Its DART** (`iommu@24a808000`) is neither locked nor translating when
  the kernel comes, and nothing else uses it: it is reset, and stream 0
  (the coprocessor) and stream 7 (its DMA controller) translate. No power
  domain has to be switched on.
- **RTKit** starts as for the other coprocessors (protocol 12, 8 ms); the
  firmware lists the application endpoints 0x20 to 0x22, 0x24 to 0x28,
  each with an AFK ring pair (the audio endpoint asks for 0xb8000 bytes,
  the others for 0x10000). Its services announce themselves once every
  endpoint is started: "SPUApp" and "i2c" (0x20), "als" (0x24), "wakehint"
  (0x25), "aop-audio" (0x27), "aop-voicetrigger" (0x28). The firmware's
  log is Linux' line for line ("aop-audio v240.10 ... ready!!", "AOP IS
  READY", "PDMDev<pdm0> LPClkCfg=Src:pll ,Freq:2400000").
- **AFK is not the display coprocessor's transport.** The DCP driver talks
  to IOMobileFramebuffer through a call/callback protocol of its own; the
  rings and EPIC had to be written (`apple_afk.cpp`), for both
  coprocessors' later use.
- **The audio service** answers each call in 60 to 350 us. The
  microphones go "idle" -> "pw1 " -> "pwrd" (2 ms and 0.6 ms) and back;
  the DMA controller is set up only once they are "pw1 ", when the AOP has
  powered it.
- **The DMA controller's wired interrupt is its output 2** (AIC 321); the
  first two outputs are empty in the device tree.
- **The Media Kit's multi_audio add-on does not take floats**
  (`select_format()`), so the driver converts to 32 bit integers, with the
  gain, while it hands a buffer over. It also kept a device that only
  records exchanging buffers after its last consumer left, which kept the
  microphones powered: a record-only device's thread now stops with its
  last connection.
- **The levels are low.** A quiet room reads -88 dBFS (Linux the same):
  the driver's gain starts at +20 dB. The third channel is 3.6 dB louder
  than the other two, under Linux too.
- **One owner, kept loaded.** The coprocessor is started once; the
  microphones and the light sensor are two services of it. A legacy
  driver that owned it and was linked into two directories
  (`audio/hmulti`, `sensor`) was reloaded by the device file system at
  boot (a driver found again in another directory counts as updated and
  is reloaded while nothing has it open), and the new instance could not
  start the quiesced AOP again ("its DART: Device/File/Resource busy"):
  no microphones. The AOP is a module now (`generic/apple_aop`,
  `B_KEEP_LOADED`), and two thin drivers publish its devices.
- **The light sensor needs its calibration.** The firmware finds the
  sensor itself (its log: "VD6286 device found"), answers the calibration
  (193 bytes of Apple's data from the vendor firmware archive) and the
  interval with 0, and sends a report of 122 bytes every 200 ms, the lux
  as a float at 0x28. Without the calibration it takes the interval,
  answers 0, and sends nothing (m1n1's CT720 answered the calibration
  with 0xe00002bc instead). The plan expected uncalibrated readings.
  The sensor name comes as a "string" reply (subtype 0x8a): "Redbird".

### The image signal processor (camera)

- **Not RTKit.** The ISP's firmware (13.5: "RTKit 2062.141.1", release
  47.608b) is loaded by Apple's boot loader and waits; its CPU starts at
  the physical address in its RVBAR (0x800b0c000, the code's own place,
  reached through the coprocessor's DRAM window, not the DART). Three
  handshakes in eight "GPIO" words follow: the firmware posts 0x8042006
  with its channel count, where its boot arguments go and how much heap it
  wants (35 MiB); the host answers with the arguments' address and
  0xf7fbdff9; the firmware names its channel table; the host posts
  0x8042006 and waits for 0. Then rings of 64-byte messages, a doorbell
  bit per ring, one interrupt for all (AIC 246).
- **Without the DART's address filter the firmware never answers.** m1n1
  sets up the ISP DART's DAPF from the ADT at every kernel boot; from
  m1n1's proxy (no kernel boot) the coprocessor ran into status 0x28 with
  no DART fault and no first handshake, until the filter was written (by
  m1n1's own `dapf_init_all()` or the ADT's `filter-data-instance-0`).
  The fabric and power writes of m1n1's Python ISP model were not needed.
- **Three DARTs, one address space from 0.** The firmware's code and data
  sit at device addresses 0 to 0xe54000, m1n1's heap for it up to
  0x1000000 (the device tree's `iommu-addresses`), and everything the host
  gives it comes after. Two of the three DARTs cannot bypass; all three
  get the same table.
- **The firmware asks for a lot.** 143 MiB at 1080p (its heap, temporal
  filter, pyramids, twelve 4 MiB raw buffers, statistics), much of it in
  pieces of up to 1 MiB, which the DART maps as one run.
- **Power domains with "force" flags.** Three of the ISP's 14 domains are
  marked `apple,force-disable`/`apple,force-reset`: before they are gated
  their device is disabled and held in reset, as Linux' pmgr driver does
  (dual-licensed, used under MIT). A coprocessor that was left running
  does not stop at its own reset; switching the domains off does.
- **The calibration file is padded**: the firmware gets it without its
  trailing zero words (13996 of 14016 bytes), the length Linux sends too.
- **The rate is the auto exposure's** (15 to 30 frames a second are asked
  for): 30 in daylight, 24 at dusk, Linux the same.

### Sleep (suspend to idle)

- **There is no sleep state to call**, so sleeping is idling well:
  `arch_s2idle.cpp` disables every CPU but the boot CPU, keeps that one
  at real-time priority in a loop of its own (user land and the kernel's
  threads stand still) and lets it wait in deep WFI with no timer armed
  but the sleep's. The disabled cores wait in deep WFI in their idle
  threads. The core's timer and the AIC wake a core in deep WFI (see
  "Idle cores"), so a timeout needs nothing more.
- **The power button is a message in a mailbox that nobody reads in a
  sleep.** The SMC's notifications are polled (`apple_smc`'s thread looks
  every 100 ms), and that thread cannot run while the boot CPU is taken.
  The mailbox (ASC v4) has four interrupts in the device tree; its
  "recv-not-empty" (AIC 403, vector 435) is a level that drops once the
  messages are read. The module switches it on for the sleep only, and the
  sleeping thread reads the mailbox after every wake-up, with a check with
  interrupts disabled right before it waits, so that a message that came
  between its last look and the WFI is not missed. OpenBSD's `aplsmc(4)`
  marks the same mailbox as a wake source and masks every other interrupt
  in the AIC for its sleep.
- **The SMC answers in about 185 us**, also when nothing waits for the
  answer: a command sent 5 s into a sleep with no timer armed after it
  ended the sleep 188 us later (natively), which is how the wake
  interrupt was shown to work without anyone pressing the button.
- **The display pipe is what a sleep can save.** With the backlight off
  the idle Mac takes 12.8 W, asleep 12.3 W; with the pipe powered off (as
  Linux does for DPMS off: a swap that clears the layers, abort_swaps,
  last_client_close, setPowerState(0)) 4.4 W. The coprocessor itself
  stays up, as Linux keeps it in its sleep: setPowerState(1), the mode,
  and a swap that names the boot frame buffer as layer 0 bring the pipe
  back in 0.2 s, with the layer registers at the boot frame buffer's
  address again. The swap's surface is the boot frame buffer described
  as Linux describes a linear frame buffer (`dcp_surface`, 0x22c bytes on
  13.5; format `w30r` as m1n1 sets it). Off by default
  (`sleep_power_off`), as nobody has seen the picture after it yet.
- **Then USB.** A bus with a disk on it stayed running in a sleep (the
  rule from x86, for card readers); on Apple Silicon it goes to U3 like
  the others (`idle_suspend_disks`), which took the back-left bus with
  its hubs, keyboard, mouse, stick and card reader from 4.4 to 2.9 W
  (pipe off) and from 12.3 to 10.9 W (pipe on); all of them were back
  after each of 20 sleeps.
- **The rest is small.** The SSD's controller asleep (RTKit's sleep, as
  for a restart) saved nothing measurable, with its power domains off
  0.04 W; four domains the boot loaders leave on and nobody uses (the
  external display's coprocessor, the neural engine, the logic analyser)
  0.11 W. A domain is switched off only when no domain that depends on
  it is on, and on again before the drivers resume. The settings file of
  a module in a sleep has to be read before the devices suspend (the
  SSD's controller may be asleep afterwards): `sleep_prepare` of the
  platform hooks.
- **Linux goes lower, but did not come back.** Its `pm_test devices`
  (every driver suspended, then a timed resume) took the plug to 0 to 3 W
  and never resumed; the 0 W of its full s2idle may have been the same.
  Measured part by part with its pipe off: USB 1.3 W, Wi-Fi's radio
  0.26 W, Ethernet 0.17 W, Bluetooth nothing (LAB.md, "Sleep").
