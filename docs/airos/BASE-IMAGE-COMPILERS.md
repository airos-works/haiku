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
