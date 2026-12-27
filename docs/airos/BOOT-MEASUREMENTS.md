# Measuring desktop readiness

The desktop is ready when Tracker and Deskbar have each answered a scripting
request and reported at least one window. Three seconds later, both must answer
again. This catches desktops that appear and immediately stop responding. The
three seconds are outside the measurement. The probe does not time the first
paint, network setup or the end of background work.

## Record a boot

Build [boot_probe.cpp](../../tools/airos/boot_probe.cpp) on Haiku or with the
matching Haiku cross compiler. Use the same binary in both images.

```sh
g++ -O2 tools/airos/boot_probe.cpp -o boot_probe -lbe
cp boot_probe ~/boot_probe
```

On a disposable test image append this line to
`~/config/settings/boot/UserBootscript`. Keep the desktop and the other startup
programs enabled. Make sure serial debugging is enabled and the serial log is
captured from power-on.

```sh
/boot/home/boot_probe > /dev/dprintf 2>&1 &
```

The probe polls every 25 ms with bounded message waits. The `BOOT_PROBE` lines
give microseconds from Haiku's `system_time()`. Keep the entire log, including
`healthy`. Treat a panic, a missing or failed probe, a debugger entry or a
timeout as a failed boot. Keep failures separate from the times.

On the host, give [boot_times.py](../../tools/airos/boot_times.py) one file
per boot. Put corresponding pairs in the same order, for example by naming
the files `01.log`, `02.log` and so on in each directory.

```sh
python3 tools/airos/boot_times.py --x86 --check before/*.log --compare after/*.log
python3 tools/airos/boot_times.py --elapsed --check before/*.timed --compare after/*.timed
```

Run one comparison for each machine, boot medium and boot type. With
`--check`, a higher candidate median or a negative median paired saving
returns exit status 1. Invalid logs or mismatched pairs return 2. A small
difference can be noise. Inspect the individual boots and repeat the
comparison before attributing a slowdown to a change.

* By default the script reports guest uptime at `ready`. The point where the
  hardware timer starts differs between architectures.
* On x86, use `--x86` to include firmware and loader time. The
  [x86 kernel](../../src/system/kernel/arch/x86/arch_cpu.cpp) resets the
  timestamp counter when synchronizing multiple CPUs. The tool reads the
  `scheduler_init: found ... logical cpu` line and adds the intervals from
  `boot: firmware ...` only if the kernel reports more than one CPU. On a
  single CPU those intervals already count toward guest uptime. Keep both
  lines in the log.
* For a launch-to-desktop measurement, record the host's monotonic time
  immediately before starting QEMU. Prefix every serial line with seconds
  elapsed since then, such as `    32.635 BOOT_PROBE ready 32480102`.
  `--elapsed` reads that prefix. It includes firmware and the time to deliver
  the serial message. Use an unbuffered serial capture.

## Cross-check without serial logging

For a second measurement on a disposable writable disk, set
`serial_debug_output false` in the guest's kernel settings. Redirect the
probe's output to a new file on the boot volume instead of `/dev/dprintf`.
Save its exit code, sync, allow the other startup programs to finish and
shut down cleanly. Read the log and exit code from the disk. Require a zero
exit code and check the system log for failures.

On x86, append the kernel log for that boot from
`/boot/system/var/log/syslog` to the probe log and use `--x86`. Take care to
exclude messages from earlier boots. On ARM64 use the default guest uptime
for this check. Host elapsed time cannot be reconstructed from the saved
guest timestamps. Compare serial-disabled trials separately.

## Compare images

1. Use identical media, compiler settings, packages, startup scripts, firmware,
   device layout and CPU allocation. When swapping binaries in a package,
   repack the same files on both sides. Read the files back and compare them
   with the intended binaries. Check the ESP, BIOS loader and any boot archive
   separately. A hybrid ISO can also contain an El Torito loader that bypasses
   the ESP when booted as a disk.
2. Use a new writable overlay on the original image for each **first boot**.
   To measure **subsequent boots**, let one first boot per image reach a healthy
   desktop, allow startup writes to finish, sync, and shut down cleanly. Use
   a new overlay on that saved disk for every subsequent trial. Always launch a
   new VM. Host filesystem caches can still be warm in both cases.
3. Alternate the order of the two images. For concurrent Pi trials, assign
   separate physical cores and swap the assignments between pairs. Keep the
   same emulator version and options throughout. Record host load and rerun a
   whole pair if the agreed load limit is exceeded.
4. Compare each machine and boot medium separately. Check both medians and the
   time saved within each pair. Also compare the loaded drivers and the
   [guest regression tests](../../tools/airos/ci/guest-tests). For a writable
   test image, run the
   [deferred directory test](../../src/tests/add-ons/kernel/file_systems/packagefs/deferred_directories_test.sh)
   after startup. It activates and removes temporary packages.

## Test setup

The December 2026 comparison used QEMU 10.2.1. The desktop probe ran on both
images. These times describe the emulators and the selected workloads.
Physical firmware, storage and device delays need measurements on the boards.

| Guest | Configuration | Clock |
| --- | --- | --- |
| x86_64 UEFI | KVM, Q35, host CPU, OVMF, NVMe or USB storage | x86 firmware + loader + guest |
| x86_64 BIOS | KVM, Ivy Bridge, SeaBIOS, EHCI USB storage | x86 firmware + loader + guest |
| ARM64 UEFI | TCG, virt, Cortex-A72, EDK II, NVMe or USB storage | Host elapsed |
| Raspberry Pi 4 | TCG, raspi4b, Pi loader, device tree, boot archive and SD image | Host elapsed |

The PC and virt guests had four vCPUs and 4 GiB RAM. The UEFI configurations
had an xHCI controller with a keyboard, tablet and mouse behind or alongside
a hub. The main timing runs used no network adapter. The Pi used
`-accel tcg,one-insn-per-tb=on` for the
[translation issue with this model](../rpi4/CPU-TUNING.md). This setting
greatly increases emulation time. Compare Pi with Pi under the same setting.

## Changes under test

* The boot loader reuses small BFS blocks and recently decompressed package
  chunks. On BIOS and EFI it can read an entire chunk within one extent
  without splitting the request at partial block boundaries. The
  [package reader test](../../src/tests/system/boot/package/boot_package_reader_test.cpp)
  checks repeated reads, file replacement and failed I/O.
* The kernel [reuses driver lists](../../src/system/kernel/device_manager/DriverList.cpp)
  during the device scan after mounting the boot volume. In separate
  instrumented ARM64 USB boots, scanning the same 106 nodes took 11
  directory walks instead of 689 and 61 module image loads instead of
  5,938. The lists are released after that scan.
* The Apple PCIe modules now use the name of the installed add-on. On the
  six Pi control boots the old name caused 148 to 238 failed lookups per
  boot. There were none on the candidate. USB hubs can wait for
  power while other devices are being enumerated. The first xHCI root hub
  scan can sample several connected ports during one debounce interval.
  Resets and address assignment remain sequential.
* [Packagefs](../../src/add-ons/kernel/file_systems/packagefs/package/Package.cpp)
  avoids constructing descendants that it would immediately discard in
  large directories. It still checks for indexed attributes. The package
  daemon skips empty preparation work while retaining post-install scripts.
* The app server opens ordinary font files once during discovery and reuses
  [metadata](../../src/servers/app/font/FontMetadataCache.cpp) for eligible
  fonts in unchanged system packages on later boots. Collections, variable
  fonts and user fonts still go through the full scan.

## December 2026 results

The control used the boot path from before this work. Both sides started
with the same CI media from `61b3fb58f0`, repacked with the binaries under
test. The only source change between that revision and the starting checkout
`04337216f5` was a guest test. The candidate included the loader, driver,
package, USB, font and shutdown changes. Later independent changes to power
management and USB resume were tested separately.

The table includes all 76 complete pairs in the final timed series. Before
and after are medians in seconds. Reduction compares those medians. Paired
saving is the median of before minus after within each pair, in seconds.
Faster counts pairs in which the candidate reached the desktop sooner.
The candidate was faster in 75 of 76 pairs. In every row, both the median
boot time and the median paired saving still favored the candidate after
omitting any one pair from that row.

| Configuration | Boot | Before | After | Reduction | Paired saving | Faster |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| x86_64 UEFI NVMe | First | 11.68 | 10.45 | 10.5% | 0.95 | 5/6 |
| x86_64 UEFI NVMe | Subsequent | 9.72 | 7.19 | 26.1% | 2.60 | 6/6 |
| x86_64 UEFI USB | First | 17.29 | 13.45 | 22.2% | 3.91 | 6/6 |
| x86_64 UEFI USB | Subsequent | 16.75 | 9.69 | 42.2% | 7.09 | 6/6 |
| x86_64 BIOS USB | First | 20.57 | 15.19 | 26.1% | 5.35 | 6/6 |
| x86_64 BIOS USB | Subsequent | 18.68 | 10.11 | 45.9% | 8.62 | 6/6 |
| ARM64 UEFI NVMe | First | 76.36 | 52.67 | 31.0% | 23.85 | 8/8 |
| ARM64 UEFI NVMe | Subsequent | 75.11 | 32.86 | 56.3% | 42.10 | 11/11 |
| ARM64 UEFI USB | First | 88.01 | 60.13 | 31.7% | 26.70 | 9/9 |
| ARM64 UEFI USB | Subsequent | 73.60 | 36.65 | 50.2% | 36.25 | 6/6 |
| Raspberry Pi 4 SD | First | 1149.21 | 535.30 | 53.4% | 613.90 | 3/3 |
| Raspberry Pi 4 SD | Subsequent | 1168.70 | 292.87 | 74.9% | 884.65 | 3/3 |

The x86_64 first-boot USB loader interval fell from 4.50 to 1.40
seconds on UEFI and from 6.23 to 1.81 seconds on BIOS. The x86_64 NVMe
first boot changed less. The probe started earlier after kernel entry
(6.00 to 4.42 seconds), then waited longer for both applications (2.69
to 3.78 seconds). On a subsequent ARM64 NVMe boot the interval until
the probe started fell from 53.22 to 27.46 seconds and the wait for both
applications fell from 22.12 to 5.20 seconds. These are separate medians.

One additional BIOS USB control boot hit a divide error in the loader.
The corresponding candidate boot succeeded. Both observations are excluded
from the medians and the entire pair was repeated. The faulting instruction
matched a test that injected a disk read error. The updated loader retries
the read and checks disk geometry before using the legacy fallback.

The guest boot disk was writable. On first boot the candidate builds
its font metadata cache. The Pi installer was left at the initial prompt
in both images. A subsequent boot uses the disk state from one clean
shutdown. It does not imply that a user completed the installer.

A separate Pi pair used clones of those disks with two installer choices
recorded on both images. The SD partition kept its current size and the
time zone was UTC. Both guests opened the desktop without the prompt.
The control took 1,117.11 seconds and the candidate took 289.77 seconds.
This single pair is outside the table.

The test host was shared. Individual pairs varied with load. Pi trials
used concurrent VMs on separate cores, with the assignments reversed for
the next pair. The Pi sample is small. These tests can catch a regression
in the configurations shown, but do not establish native hardware timings.

A second x86_64 check wrote the results to the boot disk with kernel
serial logging off. In ten NVMe first-boot pairs, the median fell from
9.71 to 9.40 seconds, but the median paired change was 0.23 seconds
slower. Other builds ran on the host during that test. A repeat after
those builds completed included the concurrent power, USB and audio
changes in both images. The median fell from 10.00 to 9.42 seconds.
Ten of twelve pairs improved, with a median paired saving of 0.99 seconds.

With one x86_64 CPU, 1 GiB of memory and a restricted network adapter,
NVMe first boots were more variable. The overall median improved from
20.56 to 16.64 seconds, but only two of six pairs were faster. In a
separate ten-pair repeat, nine pairs improved and the median fell from
16.57 to 14.09 seconds. QEMU had six host cores available in the first
test and two in the repeat. The guest had one CPU throughout. With
serial logging disabled on the two-core host allocation, five of seven
first boots improved. The median fell from 11.38 to 9.81 seconds.

In another serial-disabled series, giving that one-CPU guest six host
cores (12–17) produced a small slowdown. The median rose from 10.69 to
11.07 seconds, with a paired median of 0.30 seconds slower. The loader
was faster, but the probe waited longer for the desktop. Concurrent CPU
use was higher during the candidate boots. The comparison does not
establish a cause.

On the same cores both subsequent boots improved, from a median of
9.75 to 7.36 seconds. Four first-boot pairs on cores 6–11 also improved
(11.04 to 9.55 seconds). Repeating the first boots on cores 12–17 with
less host activity reduced the median from 10.36 to 9.41 seconds. All
eight pairs improved. The repeat used the same guest and kernel settings.
After the health check and two disk syncs, it requested a quick reboot
to avoid waiting for SystemUpdater during shutdown. Each trial used a
fresh disk. The earlier slowdown did not recur.

One ARM64 control and one later integration build with the changes
reported an unexpected NVMe queue completion and a failed read while
identifying partitions. Both mounted the boot volume within 0.1 seconds
of the warning and passed the desktop check. Both timings are included
in their respective series. The cause of the warnings is unknown.

An earlier Pi image stopped during a driver lookup on one boot. Four
attempts to reproduce that fault did not trigger it again. Its cause is
unknown. A separate crash at shutdown was reproduced with a delayed mixer
destructor and fixed by keeping the add-on loaded during roster shutdown.

## Desktop environment and writable package files, 27 December 2026

The local experiment `experiment-batch-boot-environment` at `f896dc62ed`
reuses the result of `uname -m` and collects three locale values and
seven directory paths in two commands. The old and new scripts produced
identical exports in normal and safe mode in x86-64 KVM. Both scripts
used the updated finddir binary for the isolated test. The median time
to run the shell, source SetupEnvironment and print the exports fell
from 129 to 58 ms. All 16 pairs improved, with a median paired saving
of 75 ms.

Full first boots compared minimum images built with the libbe changes
through `28a7f6998a`. Only the candidate included the startup changes.
The guests used four vCPUs, BIOS, IDE storage, no network and fresh
snapshots. Times include firmware and loader. All 24 boots passed the
desktop health check.

| Series | Control median | Candidate median | Paired saving | Faster pairs |
| --- | ---: | ---: | ---: | ---: |
| Alternating, 4 GiB each | 20.068 s | 16.489 s | −1.117 s | 3/6 |
| Concurrent, 2304 MiB each | 11.875 s | 12.163 s | −0.200 s | 1/6 |

The build host was busy. The alternating runs used CPUs 8–11 and
32–35. The concurrent pairs shared CPUs 0–11 and 24–35. A smaller
script cost did not translate into a consistent desktop improvement.
Keep the existing startup path and repeat on a quieter host before
considering the change.

A separate KVM test extracted the fontconfig 2.18.2 package's
`settings/fonts/conf.d` and `settings/fonts/fonts.conf` into a fresh
directory for each trial. A single `package extract` with both paths
took a median 45.9 ms versus 77.2 ms for two separate invocations.
The batch won 11 of 12 pairs. The 28 entries matched in relative path,
type, mode, file contents and symlink target. This test did not compare
extended attributes, overlapping paths, error recovery or full package
transactions. The package daemon is unchanged.

## Virtual disk comparison, 27 December 2026

The same x86-64 minimum image through `28a7f6998a` booted from a fresh
snapshot on three virtual disks. Each of the six groups started three
KVM guests together on CPUs 0–11 and 24–35 of the shared host. Each
guest used SeaBIOS, four vCPUs, 2304 MiB and no network. Launch order
covered all six permutations. All 18 boots mounted the expected disk
and passed both desktop checks. These are first boots.

| Controller | Median loader | Median desktop including firmware | Median paired saving vs IDE |
| --- | ---: | ---: | ---: |
| IDE | 6.169 s | 15.269 s | — |
| NVMe | 1.521 s | 8.861 s | 6.408 s |
| virtio-scsi | 1.483 s | 8.449 s | 6.820 s |

Both alternatives beat IDE in every group. Use one controller throughout
a comparison. These numbers measure virtual storage and host contention.
They do not predict the startup time of physical machines. Keep the
separate CD, USB and NVMe smoke tests for their boot path coverage.

For a local NVMe run with a bootable raw image, use the following drive
options. For virtio-scsi, replace the final device as shown.

```sh
-drive file=haiku-minimum.image,format=raw,if=none,id=d,snapshot=on \
-device nvme,serial=bench,drive=d,bootindex=1

-drive file=haiku-minimum.image,format=raw,if=none,id=d,snapshot=on \
-device virtio-scsi-pci,id=s -device scsi-hd,drive=d,bus=s.0,bootindex=1
```

The separate `if=virtio` test reached the kernel quickly, but failed
to find a boot partition. The x86-64 package omits `virtio_block`.
Exclude this configuration from desktop timings.
