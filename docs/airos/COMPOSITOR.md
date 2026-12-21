# Experimental window compositor

Both compositing and Vulkan are **off by default**. On a supported NVIDIA
display, enabling Vulkan also enables direct presentation. The compositor
keeps the blended image in VRAM and writes only the damaged rectangles to
the active display buffer. The X399 test confirmed that this saves the
readback cost. The parallel CPU model was still faster on that workstation.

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
   CPU compositing. Move a large window and reopen Appearance. **Vulkan
   (direct display)** means the last Vulkan frame reached scanout directly.
   **Vulkan (buffered display)** means the direct path has not run yet or
   the last GPU frame used the drawing buffer. The status is sampled when
   opening Appearance. Debug output logs the first direct Vulkan frame and
   every 600th one after it.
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
  pixels. Buffered frames use the existing output flush, cursor, scaling
  and capture paths. `B_TRANSPARENT_WINDOW` uses straight alpha. Terminal can produce
  it in software or through its separate GL renderer. Translucent panes with
  inline images use software rendering.
* The Vulkan backend loads the system loader dynamically. Its compute shader
  implements fills, opaque copies, uniform opacity, per-pixel alpha,
  corner coverage, shadows and glow. It uses integer BGRA channel arithmetic.
  The blend uses one queue submission with barriers between dependent draws.
  On discrete devices, cached window pixels and the working frame live
  in device-local memory. Other devices use coherent mapped buffers directly.
* The cache tracks backing area, size and draw revision. A changed or direct
  window currently uploads its entire surface. In buffered mode, discrete
  GPUs copy the span of touched scanlines to host memory. After a fence
  completes, only dirty rectangles go into the air/OS drawing buffer. The
  normal per-output flush follows. Application drawing in Painter is unchanged.
* Updates below 65,536 pixels, excessive fragmentation, or scenes above
  the buffer limits use the CPU. The source and output buffers each have
  a 128 MiB ceiling, with additional staging copies on discrete GPUs.
  The CPU can use up to eight threads. A failed submission or fence wait
  disables Vulkan and redraws the same damage on the CPU. The initial
  warmup allows two seconds outside desktop locks. A regular fence timeout
  is 100 ms. An unconfirmed in-flight context stays allocated until exit.

## Direct display

The first backend uses the private Haiku NVK scanout import ABI also used
by [Zink and vkbench](../x399-workstation/tests/vk_haiku_scanout.h). It
requires the `nvidia_rm.accelerant`, NVK with scanout import, a single enabled
output with retrace support, a hardware cursor and a complete linear
`B_RGB32` front buffer matching the drawing buffer. Software scaling or
rotation, extra outputs, other drivers, and active screen observers keep
using buffered presentation. Hardware render scaling uses device pixels.

1. Import the published framebuffer as a Vulkan storage buffer. Check the
   actual dimensions, row pitch and allocation size. Cache the mapping by
   framebuffer address, dimensions, pitch and display generation.
2. Finish blending to private VRAM and fence it. Release desktop locks while
   waiting for older CPU updates and the next retrace. A synchronous capture
   can finish this step early. Exclusive screen ownership drops a pending
   frame and queues a full redraw when ownership returns.
3. Under exclusive display access, recheck the mapping and outstanding
   flushes. Bind the blended buffer as source and the imported buffer as
   destination. Dispatch one opaque copy per disjoint dirty rectangle and
   wait for its fence. This is a GPU copy into the active scanout surface.
   There is no page flip, so a late copy can still tear.
4. Mark the corresponding drawing-buffer pixels stale. Capture and a switch
   to a software cursor recover them on demand. If the display changes before
   the copy or the copy fails, redraw the damage from window buffers on the
   CPU. A timed-out driver can still have work in flight.

## Measurements on 21 December 2026

The X399 workstation ran NVK GP104-A on a GeForce GTX 1070, with a single
1920×1080 NanoKVM display at 60 Hz. Its installed app_server stayed in place.

**Live display.** `vulkan_scanout_test` opened an 800×600 direct window on
the uncomposited desktop. It blended a gradient over a solid background and
presented only the clips granted by app_server. All 466,970 sampled display
pixels matched over 35 frames. After five warmups, median render time was
1.186 ms and median presentation time was 0.315 ms. The combined median was
1.503 ms and p95 was 1.888 ms. Waiting for retrace and checking the visible
pixels were outside the timing interval.

**Full-frame comparison.** `vulkan_compositor_test --bench` ran the same
presentation commands against a private device-local buffer so the benchmark
could include 4K without changing the workstation display. Each scene copies
a full opaque layer and blends a second full layer at alternating alpha
192/193. Each row has five warmups and 30 measured iterations. All times
are milliseconds. CPU uses eight persistent workers. Buffered GPU includes
readback and the host copy. Direct GPU includes the final GPU copy and both
fences. All columns exclude clipping, display scheduling and scanout.

| Case | Size | CPU median | Buffered GPU median | Direct GPU median | Direct GPU p95 |
|---|---|---:|---:|---:|---:|
| Cached, first pass | 800×600 | 0.446 | 1.835 | 1.635 | 1.685 |
| Cached, first pass | 1920×1080 | 1.208 | 8.829 | 6.195 | 6.510 |
| Cached, first pass | 3840×2160 | 5.261 | 17.004 | 5.593 | 5.678 |
| One window uploaded | 800×600 | 0.437 | 1.260 | 0.722 | 0.827 |
| One window uploaded | 1920×1080 | 1.270 | 6.528 | 3.746 | 3.801 |
| One window uploaded | 3840×2160 | 5.335 | 26.586 | 14.382 | 16.003 |
| Cached, repeated | 800×600 | 0.436 | 1.095 | 0.536 | 0.538 |
| Cached, repeated | 1920×1080 | 1.235 | 4.836 | 2.100 | 2.167 |
| Cached, repeated | 3840×2160 | 5.209 | 20.165 | 9.047 | 9.191 |

The first and repeated cached passes differed substantially. Clocks were
uncontrolled. These measurements isolate composition and presentation cost.
They cannot establish desktop frame rate or input latency.

## Verification and next steps

From a configured build directory, run `jam app_server Appearance FlatDecorator
Terminal vulkan_compositor_test vulkan_scanout_test`. On x86_64 with Mesa also build
`Terminal-OpenGL`. Run `vulkan_compositor_test` on the target, then
`vulkan_compositor_test --bench`. Exit 77 means no eligible device.
Use `--software` to permit a software ICD for correctness testing. The shader
is checked in as SPIR-V in `Blend.inc`. Regenerate it with
`src/servers/app/compositor/compile.sh` after editing `Blend.comp`.

Run `vulkan_scanout_test` only on an uncomposited NVK display at 100% scale.
It needs a visible 800×600 direct window at (100, 100) with a mapped drawing
buffer. The system test for the complete compositor is to boot the prototype
with Vulkan selected, move a large window and confirm direct display in
Appearance. Check screen capture and cursor changes, then retest after a
mode switch.

* x86_64 and arm64 built the server, preferences, decorator, Terminal and
  test. The Terminal GL add-on built on x86_64 and its fragment shader
  compiled with glslang. The arm64 build lacked Mesa.
* The GTX 1070 and Linux llvmpipe each matched all 10,087,704 reference
  pixels across 24 frames. The test also checks a discarded upload, direct
  refresh, clipping, nonzero readback offsets, invalid sizes, padded output
  pitch, guard pixels, repeated presentation and stale mapping identities.
* QEMU x86_64 exercised the original desktop and CPU fallback with Vulkan
  requested. The test covered drag and release, repeated offscreen moves,
  shadows, Terminal's 75% background, Defaults and Revert.
* Before integration, run the complete desktop on hardware with the Vulkan
  driver, including Terminal GL, fractional scaling, multiple outputs,
  direct windows, screen capture, memory pressure and device loss. Check
  update synchronization during rapid resize and drawing. A window that
  cannot allocate its surface can disappear until a later retry.
* Track dirty source rectangles to reduce uploads. Compare actual
  input-to-display latency and CPU use during drag, typing and scrolling
  before choosing a default.
