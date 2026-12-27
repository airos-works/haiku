# Compiler settings in air/OS base images

Checked 27 December 2026 with Haiku `c0a0a13e2e`, airos-ci `dfda1c5` and
the local GCC 13.3 cross tools for x86-64. The image manifest records the
actual buildtools pin, compiler version and `toolchain.jam_defaults` for
each CI build. The latter includes GCC defaults before Jam overrides.

## From source to update

1. [The image workflow](../../.github/workflows/airos-images.yml) passes
   the Haiku commit and target to a fresh checkout of airos-ci. A push to
   master, the nightly schedule and manual dispatch all use this path.
2. [build-sdk.sh](https://github.com/airos-works/airos-ci/blob/dfda1c5/sdk/build-sdk.sh)
   configures the cross tools from the buildtools pin in
   `tools/rock5-itx/sources.json`. It builds host tools, `haiku.hpkg` and
   `haiku_devel.hpkg` and extracts the target SDK. At this point the image
   UserBuildConfig is absent. Generic images and the Apple image reuse
   SDK objects. Pi and Cubie have separate build directories.
3. [build-image.sh](https://github.com/airos-works/airos-ci/blob/dfda1c5/images/build-image.sh)
   assembles pinned applications, pool packages, HaikuPorts packages,
   firmware and driver libraries. Those have their own build recipes.
   Changing Haiku compiler flags leaves existing packages, Summit, Mesa
   and prebuilt compiler libraries unchanged. The script writes a
   UserBuildConfig including [the CI profiles](../../tools/airos/ci/UserBuildConfig)
   or the Apple configuration. Jam builds the image. Cubie and RISC-V
   have additional SD image assembly steps.
4. CI also builds guest tests and, on scheduled and manual x86-64 builds,
   a separate level-2 debug kernel package. The smoke job runs before
   publication. Apple has an image release only. RISC-V stays on the build
   server. The other four targets publish images and updater feeds.
   Generic ARM64 also publishes its package repository.

Jam does not track command-line changes. CI compares expanded compiler
settings and toolchain identity **before** the SDK build and again in the
image and debug directories. Changing a global setting discards the target
objects. For per-file Jam rule changes use a clean build. For a specific
translation unit, run `jam -an -c kernel` or `jam -an -c libasdrawing.a`
in a configured scratch directory and inspect `compile_commands.json`.

## Which instructions can run

[BuildSetup](../../build/jam/BuildSetup) defaults to release `-O2`.
[ArchitectureRules](../../build/jam/ArchitectureRules) and
[BootRules](../../build/jam/BootRules) separate kernel and loader options.
Debug compilations default to `-O0`. Release boot code uses `-Os`.

| Image | Target code generation |
| --- | --- |
| x86_64 | GCC defaults to `-march=x86-64 -mtune=generic`. Kernel code keeps frame pointers, disables the red zone and tree vectorization. BIOS and PXE use `-m32 -march=pentium`. EFI is 64-bit. |
| arm64, Apple, Cubie | `-march=armv8-a+crc` with no board-specific CPU tuning in the shared rules |
| Pi 4 and 5 | Same ARM64 baseline plus [Cortex-A72 tuning and inline atomics](../rpi4/CPU-TUNING.md) |
| riscv64 | `-march=rv64gc`, kernel code model `medany` |

The PC image has one x86_64 updater feed. Age is an unreliable instruction
set test. In particular the Ivy Bridge VM used for compatibility testing
lacks AVX2, so a global x86-64-v3 build would exclude it. Selecting a
different kernel cannot repair an unsupported instruction in a shared
library or application. The compiler and kernel experiments below kept
the existing userland floor. Neither measured a reason to raise it.

## Kernel selection experiment

The local branch `experiment-x86-integer-kernel` at `84700d6653` has
the two-directory recipe in `tools/airos/integer-kernel.md`. The extra
kernel enables `-mbmi -mbmi2 -mlzcnt -mpopcnt -mmovbe` with no AVX
requirement. GNU size reported 1,942,335 versus 1,942,927 text bytes.
Disassembly included 183 SHLX and 89 SHRX instructions in the second
kernel. Both kernels went in one minimum image with baseline modules.
BIOS and EFI chose the alternate on KVM host CPU and the baseline on
IvyBridge. EFI also used the baseline with BMI2 masked or the extra
file absent. The loader checks only the boot CPU. A release would need
a safe recovery path and validation on every runnable CPU.

The following are median batch times from `kernel_scaling_test --bench`
in microseconds, five samples per boot and four boots per variant in
B/A/A/B/A/B/B/A order. A was the original minimum image and B the
dual image. Both used four KVM vCPUs on the same allowed host CPUs,
4 GiB RAM and the same guest test on a shared Xeon E5-2650 v4.

| Batch | A, generic | B, integer extensions |
| --- | ---: | ---: |
| select | 4983 | 4993 |
| close range | 12249 | 11453 |
| dup | 1037 | 1095.5 |
| list teams | 2423.5 | 2399 |
| list threads | 23330 | 23441.5 |

The shifts were small relative to variation between boots and went in
both directions. These data do not justify a second production kernel.

## Targeted userland optimization

GCC 13 at `-O2` left the 2× screenshot averaging loop scalar. The
dynamic vector cost model allows an overlap check and a scalar tail.
Applied to the whole translation unit it also slowed short fractional
spans. Applying it just to `average_2x2` vectorized that loop using the
baseline instruction set. Object text grew from 2,968 to 3,833 bytes.

These times in milliseconds are from the same Haiku cross-compiled
ScaledReadback objects linked into a host driver, one pinned host CPU,
12 rotating passes, upper middle sample, identical input and output
checked byte for byte. The source was a 7680 × 2160 random pixel buffer
without a cursor. These measure the readback routine alone.

| Scale and output | Default | x86-64-v2 | x86-64-v3 | Dynamic across file | Dynamic on 2× loop |
| --- | ---: | ---: | ---: | ---: | ---: |
| 2× 3840 × 1080 | 19.83 | 19.77 | 20.70 | 11.14 | 10.86 |
| 2× 3840 × 128 | 2.41 | 2.18 | 2.17 | 0.79 | 0.71 |
| 1.5× 3840 × 1080 | 92.22 | 92.12 | 88.95 | 121.39 | 89.44 |

The [guest comparison](../x399-workstation/tests/scaledreadback.cpp)
passed all 64 cases with the scoped change on both host and IvyBridge
KVM CPU models. It covers clipping and cursors as well as both scales.
Its timing reference is an older copying implementation. Use the same
routine with and without the attribute to isolate the flag change.

## airBench follow-up on x86-64, 27 December 2026

**Retain generic -O2 for the base image.** In this trial the full-suite
index favored -O3 by 3.4%. The four individual boot pairs ranged from
−7.0% to +17.2%, with two wins each. That spread makes the gain uncertain.
The larger binaries and build diagnostics are reproducible costs.

### Image comparison

Two fresh x86-64 minimum builds from `fbed182ba7` used GCC 13.3 and
`jam -sOPTIM=-O2 @minimum-raw` or `jam -sOPTIM=-O3 @minimum-raw`.
The loader kept -Os. Prebuilt packages stayed fixed. The -O3 build had
32 diagnostics in three categories that broke the normal build. Only
the scratch build retried with `-Wno-error=maybe-uninitialized`,
`-Wno-error=nonnull` and `-Wno-error=stringop-overflow`. Each diagnostic
would need review before a production change.

| Output | -O2 bytes | -O3 bytes | Growth |
| --- | ---: | ---: | ---: |
| Kernel text | 1,942,335 | 2,218,036 | 14.2% |
| app_server text | 2,314,391 | 2,577,195 | 11.4% |
| libroot text | 1,244,465 | 1,364,083 | 9.6% |
| libbe text | 3,485,574 | 3,620,391 | 3.9% |
| Compressed haiku.hpkg | 36,255,027 | 37,719,228 | 4.0% |

The tests used QEMU/KVM with four vCPUs, 4 GiB and the host CPU model
on a shared Xeon E5-2650 v4. Both images ran the same -O2
[airBench](../../src/apps/airbench/README.md) executable after input_server
responded. The boot order was B A A B A B B A, with B the candidate.
Each boot ran `airbench --json` once. Compare the median of four run
medians per workload. The index weights all 14 speed ratios equally.
For latency, speed is baseline time divided by candidate time.

| Workload | -O2 | -O3 | Speed change | Faster pairs |
| --- | ---: | ---: | ---: | ---: |
| Poll writable pipe, µs | 1.151 | 1.053 | +9.3% | 3/4 |
| Start and join thread, µs | 61.54 | 54.63 | +12.6% | 3/4 |
| File metadata, µs | 2.136 | 2.289 | −6.7% | 1/4 |
| Buffered file write, MiB/s | 6,124 | 5,851 | −4.5% | 1/4 |
| Shell launch, ms | 5.154 | 4.833 | +6.6% | 3/4 |

Even the unchanged alpha blending code varied from −5.0% to +67.4%
between pairs. This measures a subset of the base system in a busy VM.
The physical x86-64 results follow below. This trial did not cover ARM.

Four extra pairs booted both images simultaneously on separate sets of
four physical cores on one socket, swapping sets in A B B A order. Each
ran individual standard tests. Render, select and thread ran twice per
boot, aggregated by median. The select advantage disappeared (−0.4%).
Starting and joining a thread was 26.2% faster by the ratio of medians
but won only two pairs. Buffered writes improved in all four pairs
(+13.5% overall), reversing the sequential result. This is a cached
1 MiB file under /tmp. Neither trial measures persistent disk throughput.

### Kernel and application checks

The same executable ran port, select, thread and stat in eight alternating
boots of the two hrev60207+5071 images from the integer kernel experiment.
The serial logs confirmed which kernel loaded. The BMI build improved
select by 11.6% and thread by 33.0%, but thread changes spanned −23.7%
to +168.7%. Ports slowed by 5.2% and metadata by 8.8%. The combined evidence
still favors shipping one kernel.

A separate quick screen rebuilt airBench and its graphics code ten ways
on a fixed OS. Three shuffled passes compared -O2, -O3, -Os, -O2 with
one of -mtune=haswell, -funroll-loops, -fno-plt or -march=x86-64-v2,
-O2 and -O3 with -march=x86-64-v3, and -O2 with -mavx2
-mprefer-vector-width=256. The last three also used -ffp-contract=off.
The v3 and AVX2 profiles improved the 2× readback median by 40–46%.
The size profile lost 65% on that test. The short samples were a screen
for further tests only.

The local `airbench-readback` branch at `e13fbb30d3` limits AVX2 to one
averaging loop, at least 32 pixels wide and up to 8 MiB of paired input.
Both the host and Ivy Bridge CPU models passed 104 byte-comparison cases,
including clipped rectangles, cursor overlays, scalar tails and widths
around the threshold. In six standard runs per binary in A B B A order
the host model rose from 522 to 621 Mpixel/s (+19%). Ivy Bridge took the
fallback and measured −6.8%. The same Haiku objects in a Linux driver
pinned to one CPU gave −2.5% at 512 × 512 and −3.0% at 3840 × 128 by the
median of ten destination offsets, each tested in 20 alternating pairs
with thread CPU time. The experiment stays off master pending repeatable
gains on physical air/OS systems across capture sizes and CPU families.

### Physical X399 validation, 27 December 2026

**Keep the existing 2× loop.** The ASUS Prime X399-A's Threadripper
1950X (16 cores, 32 threads) reported AVX2, x86-64-v2 and x86-64-v3
through GCC's runtime CPU checks under air/OS. The default AVX2 variant
that had looked promising in the VM nearly halved throughput here.

The installed x86-64 system stayed at hrev60207+4608 for these comparisons.
Rebuild airBench, including ScaledReadback.cpp, with GCC 13.3 and run
`airbench --test readback --json`. The table gives the median of 12
standard runs per build, each with seven samples at 512 × 512 output
pixels. Six passes ran the four builds in forward then reverse order.
Both explicit AVX2 builds used -O2 -mavx2 -ffp-contract=off with the
indicated -mprefer-vector-width.

| Build | Mpixel/s | Change from current |
| --- | ---: | ---: |
| -O2 before `ab5e286f79` | 401.6 | −71.2% |
| -O2 with dynamic vector cost on the loop | 1,396.0 | baseline |
| AVX2, 256 bits | 723.0 | −48.2% |
| AVX2, 128 bits | 1,548.7 | +10.9% |

The existing cost-model change delivers 3.48× the old throughput here.
This measures the averaging routine alone. A desktop screenshot also
involves the server, graphics driver and memory transfers.

In separate tests of runtime dispatch, the bounded AVX2 path from
`e13fbb30d3` fell from 1,396.5 to 719.2 Mpixel/s (−48.5%). Changing only
`target("avx2")` to `target("avx2,prefer-vector-width=128")` raised
throughput from 1,398.3 to 1,529.5 Mpixel/s (+9.4%). Each comparison
used 12 runs per binary in alternating A B B A and B A A B blocks.
Both variants passed 104 byte comparisons on the X399.

A second driver alternated the functions in the same process, checked
identical output and measured 12 pairs per size. The table shows the
median paired speed change across three batches for the default AVX2
variant and six for the 128-bit preference.

| 2× output | Default AVX2 | Prefer 128 bits |
| --- | ---: | ---: |
| 512 × 512 | −48.4% | +9.6% |
| 1920 × 128 | −48.1% | +9.4% |
| 3840 × 128 | −22.1% | +1.4% |
| 1920 × 1080 (fallback) | +0.9% | +0.6% |
| 3840 × 1080 (fallback) | +0.1% | −0.2% |

The 15-build quick screen added -O2 and -O3 with -mtune=znver1,
-O2 with -march=znver1 and the 128-bit width preference on each of the
-O2 AVX2 and v3 builds to the ten profiles above. The three additional
ISA-specific builds used -ffp-contract=off. Three shuffled orders and
their reverses gave six runs per build. The geometric mean across 14
workload speed ratios changed by −0.7% for -O3, −0.6% for -O2 with Zen
tuning and −5.3% for -O2 with v3. Only airBench and its graphics code
were recompiled here. There is no broad win to justify raising the CPU
requirement. Check other CPU families and end-to-end capture times
before pursuing the narrower AVX2 path.

#### Base libraries on the X399

The first restart used NVMe because the NanoKVM USB connection was
detached. This comparison isolates **libroot and libbe** from the two
minimum images. The later cold boots compare the complete images.
The installed kernel and servers stayed at hrev60207+4608. airBench
reports hrev60207+5074 from the loaded libroot in this test.

For each build, put the two shared libraries from the minimum package in
a separate directory. Run the same -O2 executable in a fresh process with
`LIBRARY_PATH="$dir:/boot/system/lib" airbench --json`. Verify file hashes
and check both paths in `listimage` during the warm-up suite for each
build. Use A B B A B A A B B A A B A B B A for the timed suites, with
A for -O2. The -O3 build kept the warning exceptions described above.

The 14-workload index changed by −0.01% using the median of eight runs
per build. The eight adjacent pairs ranged from −1.9% to +0.8%. The
largest changes were 8 MiB copies (+6.8%, six wins) and buffered writes
(−4.1%, three wins). The 1 MiB writes go to a temporary file and include
buffering. These results cannot establish a kernel or NVMe speedup.

The apparent copy gain did not repeat. After one warm-up per build,
`airbench --test copy --json` ran in eight A B B A B A A B blocks with
the same library selection. Median throughput was 7.635 GiB/s at -O2
and 7.655 GiB/s at -O3 (+0.3%). The candidate won 15 of 32 pairs.

#### Cold boots on the X399

With USB reconnected, the firmware still selected the installed NVMe by
default. F8 and the UEFI NanoKVM entry selected the virtual optical drive
for one boot at a time. Each run reported a USB device for `df /boot`,
32 logical CPUs and hrev60207+5074. SHA-256 checks matched the kernel,
libroot, app_server and airBench to the corresponding QEMU boot.

The two `@minimum-anyboot` images used the same source (`0209dbffe0`),
GCC 13.3, prebuilt packages and -O2 airBench binary. The build variable
`OPTIM` was -O2 for A and -O3 for B, with the same lab-only warning
exceptions for B as above. The loader kept -Os. The order was A B B A,
with a full shutdown between boots. Each boot ran one `--quick` warm-up
and four standard `airbench --json` suites.

For each workload, take the median of the four run medians within each
boot, then the midpoint of the two boot medians per image. Both pairs
show the speed change for B relative to A. Pair 1 compares boots 2 and
1, pair 2 compares boots 3 and 4. The overall index is the geometric
mean of the 14 speed ratios.

**Keep the generic -O2 build.** The -O3 index changed by **+0.05%**
across the 16 suites. The two pairs gave −0.64% and +0.74%. File
metadata and shell launch improved in both pairs, but the largest
individual gain was only 3.1%. Readback changed direction across the
two pairs even though the benchmark's own code stayed fixed.

| Workload | -O2 | -O3 | Speed change | Pair 1 | Pair 2 |
| --- | ---: | ---: | ---: | ---: | ---: |
| File metadata, µs | 1.115 | 1.082 | +3.1% | +2.6% | +3.6% |
| Shell launch, ms | 2.064 | 2.013 | +2.5% | +3.2% | +1.8% |
| Start and join thread, µs | 41.814 | 41.246 | +1.4% | +1.7% | +1.1% |
| Port write and read, µs | 0.315 | 0.312 | +1.2% | +0.9% | +1.4% |
| Poll writable pipe, µs | 0.510 | 0.515 | −0.9% | −1.1% | −0.6% |
| Dependent reads, ns | 26.949 | 27.458 | −1.9% | −2.2% | −1.5% |
| 2× readback, Mpixel/s | 1,361.828 | 1,327.689 | −2.5% | −6.6% | +1.7% |

These are selected workloads from one machine with two boots per
image. Repeated suites within a boot share the same system state.
The file tests use temporary, cached or buffered data. The experiment
measures neither persistent storage throughput nor time to boot.
The small differences do not justify the larger binaries and build
warnings seen with -O3.

#### Profiling the 128-bit readback candidate on the X399

The width preference matters, and so does the distance between source
rows. On the installed system the 512 × 512 airBench readback test
rose from 1,374.8 to 1,476.6 Mpixel/s (+7.4%) for the bounded 128-bit
AVX2 variant. The equivalent AVX build reached 1,487.5 (+8.2%). Each
median covers eight standard runs. Four blocks ran current, AVX, AVX2
and then the reverse order. Only the averaging function got the target
attribute. The rest of the benchmark retained generic -O2.

GCC 13.3 produced identical 930-byte averaging functions with
`target("avx,prefer-vector-width=128")` and
`target("avx2,prefer-vector-width=128")`. Both use XMM registers.
The AVX variant changed the runtime check to match. It passed 104 pixel
comparisons on the physical X399 and on Ivy Bridge and Nehalem QEMU
CPU models. The latter exercises the fallback. This result applies to
this compiler and loop. Keep the runtime check consistent with the
declared target even when the emitted instructions happen to match.

A separate driver linked the four Haiku objects into one process. Each
layout ran 32 rounds over eight source and destination offsets. Each
offset used four balanced orders. The input was deterministic random
pixel data, with the same output required byte for byte. Speed changes
are median paired ratios. Stride is in source pixels. The extended test
raised the paired input limit from 8 to 128 MiB.

| 2× output | Stride | Bounded AVX2 | Bounded AVX | Extended AVX2 |
| --- | ---: | ---: | ---: | ---: |
| 512 × 512 | 1,024 | +8.5% | +8.1% | +9.3% |
| 512 × 512 | 1,920 | +3.5% | +4.0% | +3.9% |
| 512 × 512 | 3,840 | +1.8% | +1.6% | +1.8% |
| 512 × 512 | 7,680 | +0.4% | +0.7% | +0.3% |
| 960 × 540 | 1,920 | +0.9% | +1.1% | +0.7% |
| 1920 × 128 | 3,840 | +8.4% | +8.7% | +8.5% |
| 1920 × 1080 | 3,840 | fallback | fallback | −0.1% |
| 3840 × 1080 | 7,680 | fallback | fallback | +0.4% |

##### Captures through app_server

Four cold boots of a temporary minimum image based on `9ea493cb95`
exercised the real BScreen calls at 200% scaling. The instrumented
server linked the current and two bounded AVX2 implementations in
separate translation units. A test client drew a static pattern and
rotated through all six orders. It verified the selected path, call
counts and byte equality of the three readbacks before timing batches.
The two 1024 × 768 boots each ran six rounds per case. The two
1920 × 1080 boots each ran 24. All four passed the 104 reference cases.

The table reports **client speed changes** from paired batch times for
the same output size. Read uses `BScreen::ReadBitmap` with an existing
bitmap. Get includes `BScreen::GetBitmap` and deleting the new bitmap
each time. Both include server communication. Neither includes image
encoding or saving. Wins count the rounds in which the 128-bit variant
beat the current implementation.

| Framebuffer | Output | Operation | 128-bit | Wins | 256-bit |
| --- | --- | --- | ---: | ---: | ---: |
| 1024 × 768 | 512 × 384 | Read | +8.1% | 12/12 | −44.0% |
| 1024 × 768 | 512 × 384 | Get with cursor | +6.0% | 10/12 | −24.4% |
| 1920 × 1080 | 128 × 128 | Read | +6.1% | 48/48 | −28.5% |
| 1920 × 1080 | 960 × 128 | Read | +8.4% | 48/48 | −44.8% |
| 1920 × 1080 | 512 × 512 | Read | +2.3% | 44/48 | −34.9% |
| 1920 × 1080 | 960 × 540 | Read | −2.1% | 1/48 | −29.1% |
| 1920 × 1080 | 960 × 540 | Read with cursor | −2.2% | 4/48 | −27.8% |
| 1920 × 1080 | 960 × 540 | Get with cursor | −1.6% | 16/48 | −18.8% |

**Keep the current loop.** On the larger framebuffer the 128-bit path
saved about 8 µs on a full-width 128-row strip but cost about 15 µs
on the full screen with an existing bitmap. The 8 MiB rule admits
both. Increasing the cutoff gave little benefit in the memory tests.
If revisiting dispatch, test a smaller working set that accounts for
source stride, and repeat on other physical CPU families. These numbers
cover one Threadripper and a static desktop on the minimum image.

#### Adaptive 2× readback on the X399

The local experiment `experiment-x399-adaptive-readback` at
`dc91ca63f1` compares three versions of the same averaging routine.
The current implementation at `56c416a152` uses the dynamic vector
cost model and baseline x86-64 instructions. Both alternatives check
AVX2 support at runtime and prefer 128-bit vectors for the 2× loop.
They differ in how they decide whether to use it.

| Rule | Minimum paired width | Upper bound |
| --- | ---: | --- |
| Previous | 32 pixels | 8 MiB of paired input, 16 bytes per output pixel |
| Adaptive | 64 pixels | 4 MiB of full source rows, twice the height times the byte stride |

The stride estimate charges unused space in each source row. A 1920-pixel
source at four bytes per pixel admits 273 output rows. The next row
brings the estimate above 4 MiB. Non-2× scales, incomplete row pairs
and unsupported CPUs retain the existing paths.

On the installed system, eight standard airBench runs per build at
512 × 512 with tightly packed input measured 1,364.1 Mpixel/s for the
current code, 1,482.3 for adaptive (+8.7%) and 1,480.0 for the previous
rule (+8.5%). Both candidates select 128-bit AVX2 in this test.

A separate memory test exercised 36 layouts, each with eight offsets and
all six orders of the three implementations. It compared each output
byte with the current code. With 1920-pixel stride and 960-pixel output
width, adaptive improved throughput by 7.6% at 273 rows. At 274 rows
it fell back (−0.3%) while the previous rule gained 8.2%. The threshold
thus gives up some real gains in the standalone test.

Two cold boots of the same temporary minimum image on the Threadripper
1950X exercised 25 capture cases at 1920 × 1080 and 200% scaling. Each
case ran 24 rounds per boot with all six execution orders equally
represented. The client compared pixels before each batch and checked
dispatch and call counts across 270,288 timed calls. Both boots passed
152 reference cases each. QEMU also passed the checks with and without
AVX2 exposed to the guest.

These are median paired client speed changes against the current
`-O2` build. Read reuses an existing bitmap. Get includes allocation
and deletion. The timings exclude encoding and saving. The adaptive
rule used the current loop for all rows marked fallback.

| Output | Operation | Adaptive path | Adaptive | Previous |
| --- | --- | --- | ---: | ---: |
| 960 × 128 | Read | AVX2 | +7.4% | +7.7% |
| 960 × 256 | Read | AVX2 | +8.0% | +7.6% |
| 960 × 273 | Read | AVX2 | +7.2% | +7.1% |
| 960 × 274 | Read | fallback | 0.0% | +7.3% |
| 960 × 320 | Read | fallback | +0.2% | +6.7% |
| 640 × 360 | Read | fallback | −0.2% | +6.8% |
| 512 × 384 | Read | fallback | −0.9% | +6.4% |
| 512 × 512 | Read | fallback | +0.1% | +2.4% |
| 960 × 540 | Read | fallback | +0.8% | −3.1% |
| 960 × 540 | Read with cursor | fallback | +0.3% | −2.3% |
| 960 × 540 | Get with cursor | fallback | +0.3% | −1.8% |

**Keep the current production loop.** The adaptive path won all 48
rounds at each of the first three sizes and avoided the full-screen
slowdown. The small changes on fallback do not indicate an AVX2 gain.
The 4 MiB cutoff is too conservative here. The previous rule won all
48 rounds even at 960 × 320 and 512 × 384, but only two rounds at
960 × 540. A 6 MiB limit would admit up to 409 rows at this stride.
Test around that boundary on the X399 and a second physical CPU
family before choosing a cutoff. The live measurements cover one
framebuffer stride and a static desktop.

#### Testing a 6 MiB source span on AMD and Intel

The local branch `experiment-x399-6mib-readback` at `ed330f1af9` raises
only the adaptive rule's limit. It still requires at least 64 paired
output pixels, 2× scaling and runtime AVX2 support. At a 7,680-byte
stride the limit admits 409 output rows (6,282,240 bytes) and rejects
410 (6,297,600 bytes). At an 8,192-byte stride the limit admits exactly
384 rows. The controls in this experiment were the current `-O2` loop
at `10d17063e5` and the earlier 8 MiB paired-input rule. The 4 MiB
results above came from separate boots.

##### Standalone tests on the installed systems

The X399 (Threadripper 1950X) and X12 Detachable (Core i7-1180G7)
ran identical, checksum-verified binaries. Both reported AVX2. Standard
`airbench --test readback --json` results are medians of eight run
medians per build with tightly packed 512 × 512 output.

| Machine | Current Mpixel/s | 6 MiB Mpixel/s | Change | 8 MiB Mpixel/s |
| --- | ---: | ---: | ---: | ---: |
| X399 | 1,388.0 | 1,518.4 | +9.4% | 1,517.4 |
| X12 | 1,551.1 | 1,534.4 | −1.1% | 1,539.1 |

A second test compared bytes and timed all six execution orders at
eight offsets per layout. Of 52 layouts, 30 met the 6 MiB rule.
Across these 30 layouts the median of the paired speed changes was
+8.4% on the X399 (range +3.8% to +9.6%) and −0.1% on the X12
(−2.3% to +1.0%). Each layout has equal weight. The table shows
selected layouts with 1,920 source pixels per row. The X12 ran only
these standalone tests and airBench.

| Output | X399 6 MiB | X12 6 MiB |
| --- | ---: | ---: |
| 960 × 128 | +9.0% | +0.1% |
| 960 × 274 | +9.5% | −0.2% |
| 960 × 320 | +8.4% | +0.2% |
| 960 × 384 | +6.7% | −0.1% |
| 960 × 409 | +3.8% | −1.2% |
| 512 × 409 | +8.9% | −0.1% |

##### Live captures on the X399

Two cold boots of a temporary minimum image at 1920 × 1080 and 200%
scaling exercised 40 cases. For each case, the client ran all six
orders four times per boot, checking bytes before timing and verifying
server calls and dispatch counts. The table shows median paired speed
changes for `BScreen::ReadBitmap` with a reused bitmap, without a cursor.
Wins count rounds faster than the current loop, including on fallback.

| Output | 6 MiB path | 6 MiB speed | Wins | 8 MiB speed |
| --- | --- | ---: | ---: | ---: |
| 960 × 128 | AVX2 | +7.5% | 48/48 | +7.6% |
| 960 × 274 | AVX2 | +6.9% | 48/48 | +6.8% |
| 960 × 320 | AVX2 | +5.4% | 48/48 | +4.8% |
| 960 × 360 | AVX2 | +3.4% | 48/48 | +3.0% |
| 960 × 384 | AVX2 | +1.9% | 46/48 | +1.2% |
| 960 × 400 | AVX2 | +1.3% | 43/48 | +0.6% |
| 960 × 409 | AVX2 | +1.0% | 46/48 | +0.1% |
| 960 × 410 | fallback | +0.2% | 31/48 | 0.0% |
| 960 × 432 | fallback | +0.1% | 30/48 | −0.8% |
| 960 × 448 | fallback | +0.5% | 37/48 | −1.5% |
| 960 × 540 | fallback | +0.8% | 42/48 | −3.0% |
| 512 × 409 | AVX2 | +5.2% | 48/48 | +4.9% |
| 512 × 410 | fallback | +0.5% | 36/48 | +4.9% |
| 128 × 409 | AVX2 | +7.0% | 48/48 | +5.8% |
| 128 × 410 | fallback | +2.5% | 45/48 | +6.2% |

The two boots completed 301,680 timed calls. Both passed all 168
reference cases, as did QEMU with and without AVX2. The small changes
on fallback cannot be attributed to AVX2.

**Keep the current production loop.** The 6 MiB rule recovered the
gain at 274 rows on the X399 and avoided the 8 MiB rule's full-screen
slowdown. At 409 rows, the same source span gave a 1.0% improvement
for full-width reads and 5.2% for 512-pixel reads. At 410 rows the
8 MiB rule still gained 4.9% at 512 pixels. The source span alone
therefore misses some useful cases. AVX2 support alone also failed
to predict a benefit on the X12. Any further dispatch experiment
should consider capture width and CPU model and measure live captures
on more than one CPU family before rollout.
