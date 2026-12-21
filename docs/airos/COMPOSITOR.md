# Experimental window compositor

Both compositing and Vulkan are **off by default**. Use CPU compositing for
the first desktop trial. On the X399 workstation the GPU could blend cached
layers quickly, but returning them to the desktop took most of the time in
the warmed 1080p test. A parallel CPU blend finished sooner.

## Trying it

Build the system together. The prototype changes app_server, libbe, the
decorator interface, Appearance and Terminal. Rebuild external decorators
against the matching headers before using them.

1. In **Appearance → Compositor**, enable **Window compositing**. Choose
   **Later** at the restart prompt to set other options first. Select
   **Translucent windows while dragging** and, for a GPU trial, **Use Vulkan
   when available**. Restart. Compositing needs a double-buffered display
   and little-endian 32-bit drawing buffers. Safe mode bypasses it.
2. Reopen the tab to see which backend started. With Vulkan selected,
   app_server tries a Vulkan compute queue on a hardware or virtual GPU.
   A missing loader, software-only driver or failed initialization selects
   CPU compositing. The status is sampled when opening Appearance. Look for
   `Vulkan frame` in debug output to verify actual GPU submissions.
3. Drag a window over text. The whole window should become about 75% opaque
   only while moving. Toggle shadows and rounded corners while running.
   Dark backgrounds use a glow. Corner support depends on the decorator.
4. In **Terminal settings**, choose **Background opacity** from 50% to 100%.
   This applies to the default background, leaving text and explicit cell
   colors readable. Defaults restores 100%. Without an active compositor,
   Terminal ignores a saved translucent setting and disables the control.
5. To return to CPU compositing, clear the Vulkan option and restart. To
   return to the original desktop, clear window compositing and restart.
   If startup fails, boot in safe mode and clear the settings in Appearance.

## Implementation

The window buffers, shapes, CPU compositor and preferences are adapted from
Ian Dumych's MIT-licensed [RenkuOS shape work](https://github.com/RenkuOS/Source/pull/331)
and [compositor stack through parallel CPU drawing](https://github.com/RenkuOS/Source/pull/450),
with [later corner alignment and coverage initialization](https://github.com/RenkuOS/Source/blob/fbc6824e22d00709ec38d51504851eb384b4220b/src/servers/app/WindowShape.cpp).
The corresponding pull request heads were
`a6fb863683ee13c81d66a18a41bbc7e29d64ce07` and
`1b8f0c27d2f65d7fd5d3c6dec86e38bf2f9576dd`.
The air/OS base was `1e61734c7a`.

* Each visible window draws into its own backing store. Moving a window
  usually reuses those pixels. The server clips changes against opaque
  coverage, then draws remaining layers back to front. It releases hidden
  buffers. Direct windows use a private screen-layout area and need a
  refresh every frame. A sheet keeps its full backing store while sliding.
* The air/OS adaptation converts logical damage and window bounds to drawing
  pixels. It keeps the existing output flush, cursor, scaling and capture
  paths. `B_TRANSPARENT_WINDOW` uses straight alpha. Terminal can produce
  it in software or through its separate GL renderer. Translucent panes with
  inline images use software rendering.
* The Vulkan backend loads the system loader dynamically. Its compute shader
  implements fills, opaque copies, uniform opacity, per-pixel alpha,
  corner coverage, shadows and glow. It uses integer BGRA channel arithmetic.
  A frame uses one queue submission with barriers between dependent draws.
  On discrete devices, cached window pixels and the working frame live
  in device-local memory. Other devices use coherent mapped buffers directly.
* The cache tracks backing area, size and draw revision. A changed or direct
  window currently uploads its entire surface. Discrete GPUs copy the span
  of touched scanlines to host memory. After a fence completes, only dirty
  rectangles go into the air/OS drawing buffer. The normal per-output flush
  still follows. This does not accelerate application drawing in Painter.
* Updates below 65,536 pixels, excessive fragmentation, or scenes above
  the buffer limits use the CPU. The source and output buffers each have
  a 128 MiB ceiling, with additional staging copies on discrete GPUs.
  The CPU can use up to eight threads. A failed submission or fence wait
  disables Vulkan and redraws the same damage on the CPU. The initial
  warmup allows two seconds outside desktop locks. A regular fence timeout
  is 100 ms. An unconfirmed in-flight context stays allocated until exit.

## Measurements on 21 December 2026

The isolated Haiku x86_64 test ran the same Vulkan backend and shader on
the X399 workstation with a GeForce GTX 1070 and NVK GP104-A. It did not
replace the workstation's running app_server. Each scene copies a full
opaque layer and blends a second full layer at alternating alpha 192/193.
Each row has five warmups and 30 measured iterations. Times are milliseconds.
The CPU column models the compositor with eight persistent workers. The
VRAM column is a separate submission ending at the fence with no readback.
The GPU total includes upload if needed, dispatch, readback, fence and a
host copy. All columns exclude scene construction, display flush and scanout.

| Case | Size | CPU median | VRAM median | GPU total median | GPU total p95 |
|---|---|---:|---:|---:|---:|
| Cached, first pass | 800×600 | 0.49 | 1.37 | 1.86 | 2.05 |
| Cached, first pass | 1920×1080 | 1.27 | 5.13 | 8.80 | 9.10 |
| Cached, first pass | 3840×2160 | 5.47 | 4.84 | 17.10 | 19.08 |
| One window uploaded | 800×600 | 0.47 | 0.63 | 1.26 | 1.29 |
| One window uploaded | 1920×1080 | 1.25 | 3.02 | 5.98 | 6.24 |
| One window uploaded | 3840×2160 | 5.18 | 12.08 | 24.61 | 25.10 |
| Cached, repeated | 800×600 | 0.51 | 0.31 | 0.96 | 0.97 |
| Cached, repeated | 1920×1080 | 1.34 | 1.26 | 4.34 | 4.37 |
| Cached, repeated | 3840×2160 | 5.25 | 6.43 | 18.79 | 19.98 |

The first and repeated cached passes differed substantially. Clocks were
uncontrolled. Compare the repeated cached run with the intervening upload
run cautiously. On this machine the parallel CPU model won every comparison
that returned pixels to the desktop. At 4K even the cached GPU path exceeded
a 60 Hz frame budget before scanout. These tests do not measure input latency.

## Verification and next steps

From a configured build directory, run `jam app_server Appearance FlatDecorator
Terminal vulkan_compositor_test`. On x86_64 with Mesa also build
`Terminal-OpenGL`. Run `vulkan_compositor_test` on the target, then
`vulkan_compositor_test --bench`. Exit 77 means no eligible device.
Use `--software` to permit a software ICD for correctness testing. The shader
is checked in as SPIR-V in `Blend.inc`. Regenerate it with
`src/servers/app/compositor/compile.sh` after editing `Blend.comp`.

* x86_64 and arm64 built the server, preferences, decorator, Terminal and
  test. The Terminal GL add-on built on x86_64 and its fragment shader
  compiled with glslang. The arm64 build lacked Mesa.
* The GTX 1070 and Linux llvmpipe each matched all 10,087,704 reference
  pixels across 24 frames. The test also checks a discarded upload, direct
  refresh, clipping, nonzero readback offsets and invalid sizes.
* QEMU x86_64 exercised the original desktop and CPU fallback with Vulkan
  requested. The test covered drag and release, repeated offscreen moves,
  shadows, Terminal's 75% background, Defaults and Revert.
* Before integration, run the complete desktop on hardware with the Vulkan
  driver, including Terminal GL, fractional scaling, multiple outputs,
  direct windows, screen capture, memory pressure and device loss. Check
  update synchronization during rapid resize and drawing. A window that
  cannot allocate its surface can disappear until a later retry.
* The most promising GPU work is a presentable GPU target shared with the
  display driver, with fenced ownership and a defined capture path. Track
  dirty source rectangles to reduce uploads. Compare actual input-to-display
  latency and CPU use during drag, typing and scrolling before choosing a
  default.
