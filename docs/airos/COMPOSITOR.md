# Experimental window compositor

Compositing and GPU acceleration are **off by default**. Supported Intel,
AMD, NVIDIA and Raspberry Pi 4 displays can present directly. The GPU
copies the damaged rectangles from the blended image to the active display
buffer without a CPU readback. The tests below measure rendering and
presentation separately. Desktop responsiveness still needs validation.

## Trying it

Build the system together. The prototype changes app_server, libbe, the
decorator interface, Deskbar, Appearance and Terminal. Rebuild external decorators
against the matching headers before using them.

1. In **Appearance → Compositor**, enable **Window compositing**. Choose
   **Later** at the restart prompt to set other options first. Select
   **Translucent windows while dragging** and, for a GPU trial, **Use GPU
   acceleration**. Restart. Compositing needs a double-buffered display
   and little-endian 32-bit drawing buffers. Safe mode bypasses it.
2. Move a large window and reopen the tab to check the backend. With GPU
   acceleration selected, app_server tries direct GLES on a Pi 4,
   buffered GLES on RK3588 and Vulkan on other GPUs. If no GPU backend
   initializes, it uses CPU compositing. **Direct display** means the
   last attempted direct presentation succeeded.
   **Buffered display** means direct presentation has yet to run or the
   compositor used the drawing buffer. The status is sampled when opening
   Appearance. Debug output logs the first direct frame and every 600th
   one after it.
3. Drag a window over text. The whole window should become about 85% opaque
   only while moving. Toggle shadows and rounded corners while running.
   Dark backgrounds use a glow. Corner support depends on the decorator.
4. In **Terminal settings**, choose **Background opacity** from 50% to 100%.
   This applies to the default background, leaving text and explicit cell
   colors readable. Defaults restores 100%. Without an active compositor,
   Terminal ignores a saved translucent setting and disables the control.
5. To return to CPU compositing, clear the GPU option and restart. To
   return to the original desktop, clear window compositing and restart.
   If startup fails, boot in safe mode and clear the settings in Appearance.

## Show Desktop and snapping

Press **Ctrl+F11** to slide windows toward the nearest screen edge. The
Tracker desktop and Deskbar remain interactive. Select an icon and use
**Ctrl+F11** again or **Esc** to restore the previous view and focus.
Opening a folder or activating an application brings the windows back.
The 200 ms slide uses translated window buffers. It leaves window frames,
workspace membership and minimized state alone. Modal dialogs, menus,
exclusive screens and an active drag take priority over the shortcut.

Drag a window by its tab to any edge to preview a half screen, or to
a corner for a quarter. Release on the gold preview to tile. Pull the
tab away to restore the original size. To suppress snapping, press
**Shift after starting the drag**. Holding Shift before grabbing a tab
still slides the tab. The target accounts for the tab, borders and
Deskbar. Stacks, fixed windows and windows that cannot fit their size
limits into the tile skip the preview.

In **Appearance → Compositor**, **Show Desktop** and **Snap to screen
edges** can be toggled independently. **Animate previews** controls the
motion in Show Desktop, Overview and the live switcher. Separate controls
cover workspace slides, minimize and restore, opening, closing and focus,
and the switcher backdrop. These preferences apply without restarting
the compositor and participate in Defaults and Revert.

## Frosted surfaces

**Frosted menus** and **Blur behind translucent windows** are independent
and off by default. Deskbar itself stays solid, including on systems with
the former Deskbar effect saved. For translucent window blur, place
Terminal over text and lower its background opacity. The foreground stays
sharp and the existing per-pixel alpha determines how much background
shows through. Normal windows using `B_TRANSPARENT_WINDOW` with a
transparent region can use the same effect.

The renderer assembles the layers below each surface before filtering
its backdrop. Overlapping surfaces are processed from back to front.
For a small update inside a single frosted surface, Vulkan aligns the
affected area to the original 8-pixel grid and publishes a three-tile
margin on each side. Another three tiles supply filter samples. The CPU
fallback rebuilds the entire affected surface. Ordinary glass effects
pause during window and workspace transitions.

## Application switcher

Tap **Ctrl+Tab** for the usual quick switch. Hold both keys for about
180 ms to see previews. Keep holding Ctrl while choosing a window.

- **Tab** and **Shift+Tab** cycle applications. Left and Right work too.
- **Up** and **Down** cycle the selected application's windows. The caption
  shows the window title and its position in the group. To start with
  another window of the active app, hold **Ctrl+grave accent**.
- Release **Ctrl**, press **Enter** or **Space**, or click a card to
  activate the displayed window. Press **Esc** to cancel.

With compositing active, **Appearance → Compositor → Live previews in the
application switcher** defaults to on. Changes apply the next time you
open the switcher. Turning previews off or starting without a compositor
uses the classic Deskbar switcher.

Deskbar shows up to five applications at a time and skips apps without
selectable windows. Minimized windows and windows on other workspaces
show an icon, title and status. Browsing does not restore them. Deskbar
sends app_server window IDs and preview rectangles. The compositor scales
live window buffers within the focused panel using the existing Vulkan or
CPU path. No screenshots cross the process boundary. New and newly
selected previews fade and grow over 140 ms, then update with damage.

The live switcher opens on the monitor under the pointer. Moving the
pointer or cycling applications keeps it there. A display change recenters
the panel within its current monitor or the one it moved to.

By default only the monitor with the switcher gets a blurred backdrop.
The compositor draws that monitor's desktop behind the panel, averages
8×8 pixel blocks, applies a separable five-tap binomial filter, then
expands the result with bilinear interpolation. The switcher shadow,
panel, labels and live previews are drawn last. Vulkan uses two small
scratch images after the output pixels and keeps the result on the GPU
for direct presentation. The CPU fallback uses the same integer filters.

The blurred desktop stays still while the previews update. Other
monitors keep updating, including direct windows. Cycling cards redraws
only the panel. Resizing the panel or changing the display
rebuilds the backdrop. Dismissing the switcher or opening a window above
it restores the current desktop from the window buffers. The classic
switcher and quick taps skip the effect.

To test, open Appearance and two Terminal windows. Run a command that
prints a line every second in one Terminal. Hold Ctrl+Tab and check that
its preview updates. Cycle between both Terminal windows and confirm the
chosen title matches the window activated on release. Check that the
background stays blurred during cycling and that new output is visible
on the sharp desktop immediately after dismissal. Repeat with one
minimized, then try Esc, a quick tap, and switching with previews disabled.

## Window Overview

With compositing enabled, press **Ctrl+F9** to see normal windows on the
current workspace. **Ctrl+Shift+F9** limits the grid to the focused app.
Use Tab, Shift+Tab or the arrows to select a window, then press Enter or
Space. Clicking a preview also activates it. Esc, Ctrl+F9 or clicking the
background dismisses the grid without changing focus.

Each extended display has its own grid and workspace strip. A window
straddling displays appears once, on the display containing most of it.
Mirrors share their source's grid. Arrow keys navigate by preview position
across displays. Tab and Shift+Tab follow stacking order. If the layout
changes during Overview, the grids are rebuilt and any drag is canceled.
The selected window stays selected if it is still available.

The **Show All Windows** media key also toggles Overview. On the ThinkPad
X12 Detachable Gen 1 folio, tap the notification key on **F9** with Fn Lock
off. With Fn Lock on, use **Fn+F9** for that key. Plain F9 still reaches
applications. The folio (17ef:60fe) sends Left GUI and A together. The HID
driver recognizes them only when both appear in the same keyboard report
from idle. Holding Option before typing A still produces the mapped character.

The strip across the top shows each workspace's color and window positions.
Click a workspace or press its number to switch to it (1–9, 0 for 10).
Drag a preview onto a workspace or press **Shift+number** to move the
selected window there and stay in Overview. Both methods preserve the
window's membership in other workspaces. While dragging, the original
preview dims and a smaller copy follows the pointer. The hint names the
destination workspace. Release outside the workspace strip to cancel.

Minimized windows, floating palettes and Deskbar are excluded. Menus, modal
dialogs, screen locks and exclusive screen clients take priority.

The compositor animates windows into and out of the grid over 190 ms
in each direction. Choosing a window brings it forward from its original
preview position. Canceling keeps the original stacking order. The backdrop
caches the rounded cards, drop shadows and selection border. The animation
changes the displayed geometry without resizing the applications.
The shader samples each rectangle of the window's shape separately
with bilinear filtering. The CPU fallback
uses nearest-neighbor sampling. Previews show the window's own pixels
without the underlying desktop. At rest, ordinary window updates
redraw the affected previews. Direct clients are sampled during the
transition and on interaction, with no periodic polling for Overview.
The compositor keeps only server tokens between frames and resolves the
windows again under the desktop lock. Moving the drag preview reuses the
grid backdrop until the drop target changes. The compositor repaints the
previous and current preview positions and the cards underneath. Vulkan
uses the same source surface for the card and the smaller copy.

## Workspace and window transitions

With compositing enabled, switch workspaces with Command+F1 through
Command+F12 or by clicking a workspace in Overview. The desktop slides
for a nominal 210 ms along the dominant axis of the workspace grid. A normal window
minimized by double-clicking its tab shrinks toward Deskbar over 180 ms.
Restoring it from Deskbar reverses that motion. Deskbar's frame supplies
the destination, so moving Deskbar moves the target too.

The switch changes the active workspace immediately. Before the old
buffers are released, the compositor makes one outgoing snapshot using
the CPU layer renderer. Vulkan and GLES draw the incoming layers at
their translated positions and copy the exposed strip of the snapshot.
CPU workers draw both strips in horizontal bands. Minimizing copies only the on-screen
window crop. Restore uses the live window buffer as soon as it is ready.
Both use the scaling path shared with Overview. On CPU, each worker
draws its rows of the zoom after the last backdrop filter. All workers
map source rows using the full destination rectangle.

Normally, a step advances at most 70 ms for a slide and 90 ms for a
minimize or restore. If workspace setup consumes the entire slide, the
first frame can start at the midpoint. After twice the slide duration
in setup, or 1.5 times the duration during playback, the animation goes
straight to its destination. A second switch during an active slide
cancels it and repaints the new destination without another snapshot.
Each restored window tracks its own progress.

Overlapping restores on the same workspace share one transition. Deskbar's
Show All can bring back several windows in any order. A group can wait up
to 90 ms for the initial buffers. A late window joins the zoom in progress
with at least half its duration left. Earlier windows keep moving. The
compositor draws them in stacking order until the last window finishes.
Changing focus within the group keeps it moving.
A switch or minimize replaces the active transition.

Opening and closing eligible normal windows uses a 130 ms fade and a
scale change between 94% and full size. Closing uses a snapshot and
opening uses the live window. When an opaque window gains focus, its
shadow or glow strengthens over 100 ms. The contents stay opaque.

Snapshot allocations are capped at 32 MiB. If allocation fails the switch
or minimize still takes effect. Switching while carrying a window skips the slide.
Menus, modal windows, screen locks and exclusive screen clients take priority.
Transitions stop requesting frames and release temporary pixels at completion.

## Programs on a composited desktop

A program that draws through views needs no change: its window has a buffer
of its own, exposing or moving the window asks for no redraw, and what it
draws reaches the compositor as damage. These rules are for programs that
produce frames.

- **Ask at run time.** `is_composited_desktop()` (libbe) says whether the
  desktop is composited. The answer holds for as long as app_server runs.
  Compositing is optional, so keep the other path. A program that also runs on
  systems without the function looks it up with `dlsym()`.
- **No direct connection.** Pass `B_NO_DIRECT_CONNECTION` to `BDirectWindow`
  when composited. A connected window gets a buffer the size of the screen
  that app_server searches for changes at every blank, even when the program
  draws only through views, and GPU copies into it are off. The flag has to
  be given to the constructor. A program that waits for `DirectConnected()`
  before it draws has to start without it.
- **Draw a frame with the screen's pixels.** Make the bitmap
  `BScreen::DeviceScale()` times the view's size, `B_RGB32` or `B_RGBA32`, and
  draw it with `B_DEVICE_PIXEL_BITMAP` in `B_OP_COPY`. Nothing is scaled, and
  a large frame is copied by the GPU where the driver can. Since 24 December
  2026 app_server recognizes any bitmap that lands one to one on the window's
  pixels, whichever options it is drawn with, so a plain `DrawBitmap()` at
  100 % gets the same path. The flag is still needed at fractional scales,
  where the view's size in pixels depends on its position.
- **Don't wait for the retrace, use overlays or copy into the screen.** The
  compositor shows windows at the blank itself. Waiting first delays every
  frame, and pixels put into the screen are painted over.
- **Draw what changed.** Invalidate the changed rectangles and don't redraw
  an unchanged frame: every damaged pixel is composited again.
- **OpenGL and Vulkan** need nothing. libGL, the Zink renderer and the Wayland
  server give their frames to the window when composited, instead of copying
  them into the screen. Ask for `BGL_DEVICE_PIXELS` so that a scaled desktop
  does not enlarge the frames on the CPU.

Quick Look, GLTeapot, the screen savers and GLUT programs follow these
rules. GLUT reports a composited window as fully visible unless it is hidden,
minimized or on another workspace, since no clipping list arrives.

A screen saver from elsewhere that draws only from `DirectConnected()` shows
nothing on a composited desktop; those of the system all have another way.

Checked in QEMU (x86_64, CPU compositor, 3840×2160 at 150 %): airTime, GridCraft,
MSGA, AirTop, Snap (llvmpipe), GLTeapot, a GLUT program, Quick Look playing a
video, and the savers IFS, Butterfly and Flurry. A 720p video in airTime took as
much CPU time in total as before at both scales, but at 150 % the scaling moved
from app_server (87 to 48 % of a CPU) into the player (24 to 63 %), which leaves
app_server a plain copy that a GPU can do. The GPU copy of such draws has not
been measured on hardware yet.

## 3D scenes

The [native 3D scene API](SCENE-3D.md) renders an interactive graph into
a view. AirTop uses it for CPU history, airTime for 360° frames and airShot
for perspective copies. The compositor applies window effects to the finished
view in the same way as other content.

## Window color effects

With compositing enabled, **airTime → View → Picture** offers Vivid, Black and
White, High Contrast and Warm. Choose Original to restore the original colors.
The effect works on paused video too. AirTop fades the data in its desktop
tabs toward grey while sampling is paused. airShot uses the compositor for
the brief white flash over a confirmed selection. None of these effects
changes exported images or video frames.

Include `<WindowEffects.h>` and link libbe. A window owns one list of up to
four rectangular effects. Submit the whole list in a single call, for example
to fade the view under a pause control toward grey over 160 ms.

```cpp
window_effect pause;
pause.frame = window->ConvertFromScreen(view->ConvertToScreen(view->Bounds()));
pause.initialFrame = pause.frame;
pause.color = window_color_matrix::Saturation(0.3f);
pause.duration = 160000;
status_t result = set_window_effects(window, &pause, 1);
```

- Submit from the window looper. The server copies the values. The rectangles
  use inclusive window coordinates and follow the window when it moves.
  Update them when a view moves or changes size, or when its page hides.
  Every pixel in the rectangle is affected, including child views.
  The server clips to window content and uses the drawing buffer's scale.
  Shadows, tabs, hit testing and source alpha are unchanged.
- Zero duration installs the final values immediately. Otherwise supply both
  rectangles. The starting matrix defaults to identity. The compositor eases
  between the rectangles and the matrices using smoothstep on a shared clock.
  The maximum duration is ten seconds. New submissions replace running
  animations. The last values persist until replaced or the window closes.
  Use `set_window_effects(window, NULL, 0)` to clear the list.
- Rows give the red, green and blue outputs. Each row multiplies
  `[red, green, blue, 1]` in normalized display RGB. The sum of the absolute
  weights on RGB must be at most four and each bias must be within ±2.
  The helpers provide gain with bias, contrast around mid-grey and saturation.
  In overlapping rectangles, matrices apply in array order with one final
  clamp. This is a presentation effect. A desktop screenshot includes it,
  but the underlying window bitmap stays intact. Never use it to redact data.
- A malformed list returns `B_BAD_VALUE` and leaves the old one intact.
  On a classic desktop the call returns `B_NOT_SUPPORTED`. For older SDKs,
  guard the header with `__has_include` and look up `set_window_effects` with
  `dlsym(RTLD_DEFAULT, "set_window_effects")` for older installations.

app_server partitions visible damage by rectangle membership, combines the
matrices and applies sheet dimming last. It quantizes the result to signed
Q12 once per region. Vulkan uses push constants and GLES uses uniforms.
Both transform the sampled source before blending, with no extra image
or CPU readback for this effect. CPU bands use the same integer arithmetic.
The existing display limits, device recovery and synchronous capture paths
still apply. Animations schedule visible damage up to the final frame. A
completed fade to identity takes the ordinary paint path again.

Overview and the switcher use settled effect values and track changes
independently of the window texture revision. A minimize or close snapshot
keeps its presentation at capture time. The texture cache always holds
unmodified pixels.

Run `compositor_window_effects_test` on an unobscured desktop to check
clipping, overlap order, malformed transactions, animation, movement, sheet
dimming and reset. Running it on a classic desktop checks the unsupported
result. `compositor_effects_test --require-gpu` also checks for GPU frames
with a visible color transform and verifies an effect-only update in
Overview. The color counter covers ordinary layers. Preview work counts
under its own effect.

## Implementation

The window buffers, shapes, CPU compositor and preferences are adapted from
Ian Dumych's MIT-licensed [RenkuOS shape work](https://github.com/RenkuOS/Source/pull/331)
and [compositor stack through parallel CPU drawing](https://github.com/RenkuOS/Source/pull/450),
with [later corner alignment and coverage initialization](https://github.com/RenkuOS/Source/blob/fbc6824e22d00709ec38d51504851eb384b4220b/src/servers/app/WindowShape.cpp).
The corresponding pull request heads were
`a6fb863683ee13c81d66a18a41bbc7e29d64ce07` and
`1b8f0c27d2f65d7fd5d3c6dec86e38bf2f9576dd`.
The air/OS base was `1e61734c7a`.

* Ordinary windows reserve space for the current dimensions in 128-pixel
  steps. A failed allocation requests early cleanup of idle GPU caches.
  Each visible window gets four retries at successive intervals of
  100 ms, 500 ms, 1.5 s and 4 s. The desktop schedules the earliest
  deadline and skips windows that recovered, closed or went out of view.
  Requests above the 512 MiB limit get no timer. After the last retry,
  a clipping change can still restore the buffer. Recovery queues a full
  redraw. The window thread restarts a direct connection if needed after
  the desktop finishes updating the clip.
* Each visible window draws into its own backing store. Moving a window
  usually reuses those pixels. The server clips changes against opaque
  coverage, then draws remaining layers back to front. It releases hidden
  buffers. Direct windows use a private screen-layout area. The desktop
  publishes a device-pixel snapshot of their clip while holding its write
  lock. Polling reads that snapshot because calling `VisibleContentRegion()`
  under a shared lock can race with drawing and reallocate the same region
  twice. During normal polling, the compositor subtracts opaque windows in
  front of each direct client. Transparent windows keep their live backdrops.
  Vulkan compares the remaining rectangles with the last upload. Between
  idle polls a queued redraw checks only the requested parts of a cached
  direct buffer, including areas outside the direct clip such as its title
  tab. Repeated redraws leave the next full poll at its original deadline.
  A synchronous capture still checks all visible pixels.
  Only changed bounds join the queued damage. A quiet direct window on
  a different display can therefore stay out of the frame. Limiting the
  upload to those bounds keeps later writes visible to the next poll. A cache
  miss requires a full refresh. Workspace slides and switcher previews
  can sample transformed coordinates and refresh whole sources.
  After an empty poll the worker waits up to 16.67 ms on the damage
  semaphore, rising to 50 ms after 250 ms without direct changes and
  to 100 ms after two seconds. New damage interrupts the wait. Actual
  frames keep retrace pacing. A sheet keeps its full backing store while sliding.
* An application that can draw entirely through views can pass
  `B_NO_DIRECT_CONNECTION` to either `BDirectWindow` constructor. The Game
  Kit consumes this option before creating the window. For its lifetime
  it uses ordinary window storage and view damage, with no direct daemon,
  screen-sized buffer or polling. It cannot switch to direct drawing later.
  Existing direct clients keep the polling path, including clients that mix
  view drawing with writes to their buffer.
* The air/OS adaptation converts logical damage and window bounds to drawing
  pixels. Buffered frames use the existing output flush, cursor, scaling
  and capture paths. `B_TRANSPARENT_WINDOW` uses straight alpha. Terminal can produce
  it in software or through its separate GL renderer. Translucent panes with
  inline images use software rendering. For output in a translucent pane,
  Terminal copies the completed bitmap directly, clipping partial updates to
  the changed rows. This avoids clearing the live view between frames.
  Exposed areas still use the normal window update mechanism.
* On scaled displays, `BScreen::ReadDeviceBitmap()` reads the finished
  desktop into an exact-size `B_RGB32` bitmap without the cursor. The server
  finishes pending frames and refreshes stale pixels before copying. This
  lets airShot capture a composited desktop without opening a direct window.
  A size mismatch during a mode change fails the request.
* At fractional scales a flush-left title tab uses the same outer stroke
  width as the frame, including where the tab covers the top border.
* The Vulkan backend loads the system loader dynamically. Its compute shader
  implements fills, opaque copies, uniform opacity, per-pixel alpha,
  corner coverage, shadows, glow and scaled crops. Blending uses integer
  BGRA channel arithmetic.
  The blend uses one queue submission with barriers between dependent draws.
  On discrete devices, cached window pixels and the working frame live
  in device-local memory. Other devices use coherent mapped buffers directly.
* The cache tracks backing area, size and draw revision. Each window
  accumulates invalidations in buffer coordinates, even while another
  window covers it. Only a matching cached base revision allows the
  uploader to limit its work to that rectangle. A resize, invalid bounds,
  a different revision or a direct client requires the full comparison.
  With host-cached memory the uploader skips unchanged rows.
  Changed rows omit matching 16-pixel blocks at either end. Discrete GPUs
  send up to 64 runs in one copy command per surface, followed by one
  barrier. The final run includes any remaining gaps. New surfaces and
  uncached staging memory use full copies. In buffered mode, discrete
  GPUs copy the span of touched scanlines to host memory. After a fence
  completes, only dirty rectangles go into the air/OS drawing buffer. The
  normal per-output flush follows. Application drawing in Painter is unchanged.
* Outside Overview, updates below 65,536 pixels normally use the CPU.
  Frames that need blur can still run on Vulkan. Excessively fragmented
  damage and oversized scenes fall back to the CPU. The source cache
  grows on demand up to 256 MiB and the output up to 128 MiB. The device
  descriptor range can lower both limits. Discrete GPUs also use staging
  copies.
  The CPU can use up to eight threads.

## Vulkan recovery

A runtime Vulkan failure discards pending presentation, invalidates direct
display and blur state, and redraws the full desktop from window buffers
on the CPU. A worker disposes of the failed context outside the display
and desktop locks. A confirmed device loss or a required Vulkan operation
running out of host or device memory allows a retry once no submission
is pending. This also covers initial warm-up. Failure to import optional
memory can still use the buffered path. The desktop continues drawing
on the CPU until a replacement passes its pixel check. A fresh context
starts with empty caches and queues a full redraw. The three retry delays
are 250 ms, 1 s and 4 s. Sixty completed desktop frames on the same device
renew the budget. Passing warm-up alone cannot restart the loop.

Under the [Vulkan device loss rules](https://docs.vulkan.org/spec/latest/chapters/devsandqueues.html#devsandqueues-lost-device),
a lost submit still requires a fence check. A lost wait retires the work
for resource lifetime purposes. A timeout leaves completion uncertain.
The warm-up fence has a two-second limit and runtime fences have a 100 ms
limit. After a timeout the worker checks that same fence with a zero
timeout. The delay between polls grows from 100 ms to one second. A
successful or device-lost wait releases the quarantine and requests a
full repaint in case a late display copy overwrote the CPU repair. An
ambiguous wait error leaves the mappings quarantined until process exit.
The separate Intel display blitter cannot be retired by a Vulkan fence.
An unsupported scanout import still permits buffered Vulkan.

The offscreen test substitutes error results at submit, wait and import,
then checks that the failed context rejects new frames. It also tests the
timeout state without stalling a driver. On llvmpipe, Iris Xe and Radeon
8060S the checks passed alongside the 10,087,704 reference pixels. In a
separate QEMU build, every installed device reported loss on its first
frame. After the original device and three replacements, the desktop
stayed on CPU and passed the direct clip and transition tests. This
simulation did not reset a physical GPU.

### Memory pressure tests (23 December 2026)

The offscreen Vulkan test substitutes host and device allocation failures,
including a failed fence wait. A failed wait keeps the context quarantined
even if submission reported device loss. Both llvmpipe and Iris Xe passed
these checks and the 10,087,704 reference pixels. No test exhausts
physical memory.

An isolated X12 test used the compositor wait and recovery loops with
Haiku semaphores, real Vulkan buffers and simulated damage. It injected
an allocation error after the first warm-up. The replacement finished
its first draw 312 ms after the test started. Cleanup started 99–127 µs
after a pressure request, releasing a 32 MiB source allocation in each
idle instance and retaining the one used for direct window comparisons.
The installed desktop was unchanged.

Three QEMU checks used temporary app_server builds with injected failures.

* With direct window allocations denied for three seconds, the original
  server missed both callbacks within eight seconds. With the fix,
  `compositor_direct_clip_test --recover-move` reconnected on a move at
  3.52 s and `--recover` reconnected without input at 6.13 s. With denial
  extended to 6.8 s, `--recover-late` reconnected on a move at 7.03 s,
  after all four retries. Each run matched 120 of 120 captures and picked
  up the next direct write.
* Two allocation failures followed by two device losses exhausted the
  three replacements. The resize and transition tests passed on the CPU.
* A simulated bitmap copy timed out and wrote to the old destination
  100 ms later. The CPU completed the clipped draw. The test checked the
  interior and all four margins after 250 ms without another client draw.

With the faults removed, QEMU passed the deadline, bitmap, resize, direct
clip and transition tests at 100% and 150% scaling. The separate
`delayed_message_test` queued messages for 300, 40 and 120 ms. The
original sender delivered the 300 ms message first on both QEMU and
the X12. Both delivered the messages in deadline order with the fix.

## Raspberry Pi

### Direct presentation on Pi 4

With GPU acceleration enabled, app_server tries Mesa GLES 3 on
`rpi_display.accelerant` with `/dev/graphics/v3d/0`, V3D 4.2 and
`GL_EXT_shader_framebuffer_fetch`. The compositor thread owns the EGL
context. It caches window textures by backing area and revision, uploads
changed rows or rectangles and draws only damaged regions. Opaque copies
use a simple texture fetch. Transparency, rounded corners, glows and
shadows read the underlying tile. The cache holds up to 128 textures
and 32 megapixels. Idle trimming releases the cache, composition image
and display import.

After the render fence and retrace wait, the compositor rechecks the
display generation, cursor and pending CPU writes. Mesa's
`summit_haiku_present_framebuffer` imports the firmware framebuffer and
copies the damaged rectangles from the GLES image on the GPU. The
[display probe](../../tools/rpi4/v3d_present_check.cpp) uses the same
API. Screen captures and direct-window comparisons refresh the CPU mirror
on demand. The display continues scanning the same surface throughout
the copy. Atomic page flips and tear-free presentation would require
additional driver support.

Ordinary GLES repaints accept up to 2,073,600 damaged pixels per frame.
The lower threshold is 16,384 pixels on the V3D direct path and 65,536
with buffered readback. Keeping both parts of a small resize on the CPU
avoids stalling the painter on a readback. Effects can draw smaller
regions. Workspace slides have a separate budget.
The bounding box sampled from each window must also fit within 2,073,600
pixels. For a larger backing store, upload only this box using the
original row pitch. Cache its bounds in buffer coordinates. A move
can reuse the resident pixels if they contain the new box and the
revision matches. When the change history is continuous, patch the
intersection of the changes with the entire resident box. Refresh the
box when its origin changes beyond the cached bounds or history is lost.
GLES scales clipped window pieces for minimize, restore, Show All and
Overview. It uses the CPU renderer's pixel centers and integer opacity
rounding. The glass filter reduces the backdrop into 8×8 cells, filters
along each axis and expands it back into the original image. Two small
textures are shared between filters and released at idle. Scaling and
glass shaders compile on first use. Ordinary direct-client updates,
unsupported layouts and synchronous captures still use CPU composition.

Failed imports back off for one second or until a new display generation.
After a render timeout, CPU composition continues while the worker polls
the outstanding fence. The old frame can never present. A late display
copy can overwrite the replacement frame, so the worker queues the same
damage again when that copy completes. A failed context is destroyed on
its owning thread. After an EGL startup failure, a software renderer or a
lost context, GLES can retry after one, five and thirty seconds. A working
Vulkan fallback takes precedence over those retries. After 60 GPU frames
the next outage gets a fresh retry budget. Where supported, the compositor
requests EGL reset notification and checks the GL reset status before a
new frame and on a fence timeout. A confirmed reset lets the compositor
discard the private render fence. A slow fence with no reset stays pending.
The separate asynchronous framebuffer copy still needs its callback.

Run `pi_compositor_test` on the board. It presents to a private buffer,
checks the pixels and row padding at two pitches, moves an equal-sized
crop between different origins and rejects a mismatched generation.
Exit code 77 means the required backend was unavailable.
To test the real display, enable the compositor and GPU acceleration,
restart, move a window and check for **V3D GLES (direct display)** in
Appearance and `direct V3D GLES frame` in the system log. Then run
`pi_compositor_test --rpi-display` with the desktop unobscured and at
least 901×701 logical pixels. The test moves a translucent window 40
times, reads both the exposed and covered pixels from the display, checks
the active backend, then compares native and cropped logical captures.

### Pi 4 direct display measurements, 24 December 2026

On the Pi 4 Model B with build 4629 and the updated components, an
offscreen test drew two cached layers on a 4K target. The lower one was
opaque and the upper one used both window and pixel alpha. These are
medians in milliseconds over nine warmed frames. Each column includes
its own completion wait. The copy used a private linear buffer to avoid
changing the desktop. The timings exclude retrace and window uploads.

| Damage | GLES render | GPU copy |
| --- | ---: | ---: |
| 400×225 | 1.14 | 0.30 |
| 800×450 | 2.75 | 0.86 |
| 1920×1080 | 12.16 | 4.21 |
| 2560×1440 | 21.50 | 7.46 |
| 3840×2160 | 46.07 | 16.28 |

With the real display at 3840×2160, 60 Hz and 200% scaling, moving a
translucent window over a solid background took 25.18 ms median and
25.45 ms p95 across 40 moves. The previous buffered build measured
25.48 ms and 26.06 ms. The same GLES workload at 1920×1080 and 100%
scaling took 8.65 ms median. These measurements poll the visible pixels
after each move, with an 8 ms pause between moves. Full 4K composition
still exceeds one refresh interval. Small changes can avoid most of
that work.

The physical board matched 120 of 120 direct clipping captures at each
resolution, passed minimize, restore, interrupted transitions and Show All,
and returned to direct display after both mode changes. Native and logical
readbacks matched the displayed colors.

### Buffered Vulkan and CPU fallback

If GLES initialization fails, the arm64 build with `/dev/graphics/v3d/0`
tries Mesa's `libvulkan_broadcom.so` and `vk_icdGetInstanceProcAddr`,
the same entry point as the [v3dv probe](../../tools/rpi4/mesa/vk_probe.c).
This ICD ships on the full Pi image. If unavailable, app_server still
tries the standard Vulkan loader. The compute pipeline writes a mapped
buffer and the server copies damaged rows to the drawing buffer after the
fence. Expect **Vulkan (buffered display)** on this path. The minimum
image exercises CPU fallback.

On 22 December 2026 the ARM64 minimum image booted under QEMU
`raspi4b` with the firmware framebuffer. QEMU lacks a V3D device, so
the desktop used the CPU compositor. A clipping test started during
boot saw the final direct write but missed the expected resize colors.
With a 24-second startup delay, four tests across two boots each matched
117 or 118 of 120 captures and saw the direct write. Minimize, restore,
workspace changes and interruption passed. Show All restored both windows
to their final sizes on all three runs. Only the first run captured a
frame showing both windows expanding together. A separate Linux test
loaded Mesa's llvmpipe ICD through its driver entry point and passed
the pixel comparisons.

### Pi 4 hardware, 23 December 2026

On a Pi 4 Model B running the arm64 build 4629 desktop with the updated
components, app_server logged a Vulkan frame on V3D 4.2.14.0. The offscreen
test checked 10,087,704 pixels across 24 frames, including blur, scaling,
drag preview and workspace strips. The desktop keeps its 100 ms fence
deadline. The offscreen test alone allows two seconds for large V3D draws.

The following times are medians in milliseconds for two cached layers on
an idle desktop, five samples per size. GPU time includes the fence and
copy back to the drawing buffer.

| Area | CPU, eight bands | V3D |
| --- | ---: | ---: |
| 400×300 | 1.26 | 12.30 |
| 800×600 | 5.49 | 47.22 |
| 1920×1080 | 18.91 | 201.48 |
| 3840×2160 | 75.16 | 804.35 |

On the V3D Vulkan fallback, use CPU bands above 262,144 damage pixels
or 1,048,576 source pixels. Check work again before submission to account
for overlapping layers, shadow samples and blur. The cutoff avoids losing
the GPU backend to a predictable timeout during a full desktop redraw.

On HDMI at 3840×2160, 60 Hz and 200% scaling, capturing a single frame
through the screen API can take longer than a workspace slide. Run
`compositor_transition_test --rpi-display` on an unobscured desktop to
sample the displayed pixels directly. Multiple samples can observe the
same frame. Keep the display mode fixed during
this test and `compositor_latency_test`. Both check the buffer generation.
Use the ordinary screenshot test separately at 1920×1080 and 100%.

On CPU and V3D, an idle direct window can be too large to have a current
GPU upload. Compare its unobstructed opaque rows against the drawing
buffer and skip unchanged rows. Keep polling even if all rows match.
Any area under a shadow or translucent window still needs compositing.
Explicit damage from clients always reaches the compositor.

These are median event-to-buffer times in milliseconds at 4K and 200%
scaling. Each group had four warm-ups and 64 samples. The peer was an
idle 1280×800 logical direct window on the same monitor. The test still
has to read both buffers to detect unannounced writes.

| Workload | Full redraw with peer | Row comparison with peer | No peer |
| --- | ---: | ---: | ---: |
| Cell update | 88.59 | 41.82 | 9.42 |
| Scroll redraw | 86.17 | 42.92 | 17.51 |
| Window move | 86.94 | 41.65 | 10.69 |

Run `compositor_latency_test --peer 380` to repeat the middle column.
Run `compositor_direct_clip_test --rpi-display` to check unannounced
writes after idle and under a half-transparent overlay. This option
requires an unobscured test window and a fixed mode.

Overview, Show Desktop, the application switcher and Terminal output
ran on the Pi. The separate Terminal OpenGL probe required GL 3.0, so
Terminal used software drawing. The airShot capture test returned both
1920×1080 logical and 3840×2160 native images with and without a cursor.
Animation cadence is limited at 4K. During package verification a
workspace switch reached its endpoint without a sample containing both
windows. All three final 4K runs on the idle system showed intermediate
frames in both directions, restored both windows together and passed
interruption. The 1080p screenshot test passed too. Direct clipping
matched all 120 captures at both resolutions and live writes were visible
through the overlay. Both QEMU targets passed with CPU compositing.

## Direct display

Direct display requires retrace support, a hardware cursor and a complete
linear `B_RGB32` front buffer matching the drawing buffer. Software scaling
or rotation and active screen observers keep using buffered presentation.
Hardware render scaling uses device pixels. The Pi 4 GLES backend requires
one enabled output. Its presentation path is described above. The following
Vulkan backends use platform-specific imports.

* **Intel i915** uses the Intel Vulkan driver (ANV) and the same blitter
  commands as the KMS accelerant. On an integrated GPU, Vulkan imports
  private page-aligned system memory via `VK_EXT_external_memory_host`.
  The memory type must be device-local, host-visible and coherent. The
  blitter imports those same pages with `GEM_USERPTR`. The two engines
  share the completed frame. The CPU never copies it to the display.
  The destination is a separate GEM handle to the framebuffer published
  by the accelerant via `DRM_HAIKU_IOCTL_SCANOUT`. This path expects a
  single render node, an exact device ID match and 64-byte aligned
  source and destination pitches below 32 KiB. Unsupported layouts and
  failed imports fall back to buffered presentation.
* **AMD** uses the Haiku RADV scanout import with `amdgpu_kms.accelerant`
  and a single render node. KMS rounds framebuffer allocations up to
  64×16 pixels and can reuse a larger allocation after a mode change.
  Validate the actual pitch, storage and visible extent before binding.
  No host pointer import or driver setting is required.
* **NVIDIA** uses `nvidia_rm.accelerant` and the private Haiku NVK scanout
  import ABI also used by [Zink and vkbench](../x399-workstation/tests/vk_haiku_scanout.h).
  The framebuffer becomes a Vulkan storage buffer and the private working
  image stays in VRAM.

On Intel and AMD, direct updates on multiple displays must fit entirely
inside one independently timed output. Wait for that output's retrace,
then recheck the semaphore, generation and pending copies. Spanning
updates keep the per-output shadow queues.

1. Check dimensions, pitch and allocation size. Cache the target by
   framebuffer address, dimensions, pitch and display generation.
2. Finish blending to private GPU memory and fence it. Release desktop locks while
   waiting for older CPU updates and the next retrace. A synchronous capture
   can finish this step early. Exclusive screen ownership drops a pending
   frame and queues a full redraw when ownership returns.
3. Under exclusive display access, recheck the mapping and outstanding
   flushes. Issue one copy per disjoint dirty rectangle with the Intel
   blitter or the compute shader on AMD and NVIDIA. Wait for completion before reusing
   the source. This is a GPU copy into the active scanout surface.
   There is no page flip, so a late copy can still tear.
4. Mark the corresponding drawing-buffer pixels stale. Capture and a switch
   to a software cursor recover them on demand. If the display changes before
   the copy or the copy fails, redraw the damage from window buffers on the
   CPU. A timed-out driver can still have work in flight.

### Reconfiguring displays (23 December 2026)

When the desktop changes the layout, the compositor discards any frame
waiting for retrace and drops the old scanout binding after GPU work has
finished. It clears cached direct comparisons, transitions, snap previews
and blur geometry. The next scene rebuild repaints the whole drawing
buffer even when its dimensions and address stay the same.

Run `device_copy_retry_test --outputs` to check output selection and
buffered fallback with simulated retrace semaphores. It passed in QEMU
for independent outputs, a gap, spanning damage, a moved boundary,
removal and reconnection. Run `compositor_display_change_test` and change
the layout or scale within 30 seconds, keeping its sample visible. The
test expects a stop and a buffer reset, draws a new color through the
replacement mapping and checks it in a screen capture. QEMU passed
both 100% to 150% and the return to 100%, along with the bitmap, direct
clip, resize and transition checks at both scales.

The offscreen Vulkan test now discards a completed frame before the
display copy, checks that an in-flight mapping is retained and rejects
presentation against the discarded target. It passed with llvmpipe
and Iris Xe on the X12, including all 10,087,704 reference pixels.
The X12 had one active display. Its installed desktop was unchanged.

A temporary QEMU fixture divided a 1280×800 framebuffer into a 640×800
display and a 640×640 display starting at (640, 160). With windows open,
the second display moved to (730, 40) and resized to 550×760. The test
then returned to a single display at 150%. Captures showed separate
Overview grids, a canceled drag, and the live switcher centered and
blurred on either display. The direct window passed its capture check
after the rearrangement and after the second display went away.

### X12 with an LG TV (23 December 2026)

Before the restart, connecting the LG TV SSCR2 on DP-2 yielded 46 modes.
The TV showed a test window at 2560×1440. The Intel display controllers
reported 119.998 Hz on the TV and 59.859 Hz on the 1920×1280 panel.

With the TV still attached, build 4624 restarted into `14cbb9f622`.
i915 exposed 38 modes, omitting 2560×1440 even on a second probe.
The saved layout failed at both render scales and the desktop started
at 100% with the TV at 4096×2160 and 30 Hz. Check the available modes
after a restart before assuming the saved refresh rate took effect.

With the panel restored to 150% and the TV at 1920×1080 and 100%,
app_server used Iris Xe Vulkan and separate retrace queues. Sampling
the two DRM vertical blank counters for a second each gave 59.859 Hz
and 120.000 Hz. These measure scanout. To check composition, a temporary
window moved across the boundary in ten-pixel steps. Screen captures
matched both test colors at five positions, including one with a sample
on each display.

Unplugging the display cable at the X12 and reconnecting it restored all
46 modes on the same running build. The TV resumed at 1920×1080 and
120 Hz. After selecting 2560×1440 at 120 Hz again, the panel measured
59.859 Hz and the TV 119.998 Hz. All ten color samples matched again.
The missing modes at boot remain unexplained. Interactive dragging,
Overview and switcher placement still need a visual check on both screens.

### Restoring a saved layout when the mode list shrinks

A second X12 boot with the LG attached again listed 38 modes. Compared
with the 46 entries after reconnecting, the missing timings were 2560×1440
at 120 Hz and seven 4K entries at 50–60 Hz. The list still included
1920×1080 at 120 Hz. This does not identify which part of the link
limited the available modes.

On startup or a display change, app_server first tries the saved layout
at the usual render scales. If the driver rejects it as invalid, app_server
checks each enabled display for a missing resolution. It retries with the
largest smaller mode of the same aspect ratio and nominal refresh, or the
advertised preferred mode if none match. It recalculates frames using the
saved display scales. Automatic recovery leaves the settings file alone,
so a later reconnect can restore the original resolution. An explicit
mode request from Screen or `screenmode` bypasses this retry.

The KMS accelerant also compares mode counts during its existing startup
and hot-plug checks, even when the monitor identification data stays the
same. In x86-64 QEMU, `device_copy_retry_test --outputs` verified the
1080p 120 Hz choice, the panel's 150% scale and restoration of 1440p.
A separate test with simulated DRM calls verified a change from 38 to
46 modes between the count and data reads, a drop back to 38, and no
change notification for stable counts.

A physical test still needs to confirm the fallback on a boot with
the TV attached and the return to 1440p when the link offers it again.
Check both outputs with `screenmode -d` before making any manual changes.

## Measurements on 21 December 2026

### ThinkPad X12 Detachable

The Iris Xe (Tiger Lake GT2, i915) drove a 1920×1280 panel at 150% scale.
The original desktop stayed running. `vulkan_scanout_test` rendered into
an 800×600 logical window covering 1200×900 device pixels. All 1,050,000
sampled display pixels matched over 35 frames. A separate split update
changed 65 isolated pixels across two blitter batches and preserved the 65
intervening pixels. After five warmups, the median times were 1.169 ms for
rendering, 1.295 ms for presentation and 2.474 ms combined (p95 2.714 ms).
These timings exclude retrace and the verification reads. They do not
measure whole-desktop latency. The reference test also passed with
`I915_KMS_NO_BLITTER=1` to exercise buffered Vulkan.

On the first deployed Intel build (`607d645261`), the desktop logged
direct Vulkan frames on the X12. With Summit and AirTop open, an eight-second
sample showed 7.7% total CPU and 13.8% of i915 scanout buffer samples busy.
With Summit closed and AirTop still graphing, the corresponding figures
were 2.9% and 2.3%. These are different workloads. GEM busy on the display
buffer covers pending display copies, not total GPU use. Repeat with a
static direct window on the revised build to measure the idle change.

On the desktop effects build, Iris Xe took a median 0.86 ms for a cached
1920×1280 offscreen draw and 2.10 ms with full-screen blur over 11 warmed
samples. A 1×20 pixel edit staged 1,280 bytes on average, down from the
153,600 bytes needed for 20 full rows. Median host comparison and staging
time was 0.997 ms. These figures exclude presentation and retrace.

The X12 was on AC with a full battery during the idle sample on the
preceding switcher build. Eight samples averaged 92.1% CPU idle at 48 °C.
Zero reported discharge cannot establish power consumption. For a battery
comparison, hold brightness and the set of applications constant, wait
for background activity to settle and run `power -c -i 1 -n 60` with
output redirected to a file. Compare the discharge rate, CPU idle time
and temperature. Repeat with the same scrolling workload and the glass
options both enabled and disabled.

On the rebooted desktop effects build (`c06424a5fb`), the system log
confirmed direct Iris Xe presentation. An eight-second sample reported
1.7% total CPU, including 0.8% for app_server and 0.3% for its compositor
thread. The scanout object was busy in 34 of 3,350 samples (1%). The X12
was on AC at 42–43 °C. This sample preceded the change tracking update.

In a paired 1920×1280 offscreen test on Iris Xe, a 1×20 edit took a median
0.924 ms to compare and stage with a full comparison, and 0.001 ms with
tracked changes. Mean uploaded bytes fell from 1,280 to 80. These timings
exclude drawing, acquiring the window damage and presenting the frame.
A repeat after the source budget change measured 0.870 and 0.001 ms.

### X12 follow-up on 22 December 2026

With two Summit windows and an 80% opaque Terminal in front, the running
prototype logged approximately 60 direct frames per second. Eight
four-second samples averaged 9.2% system CPU, 5.6% in WebProcess teams
and 1.8% in app_server including 1.6% in the compositor. The Intel core
thermal device read 72–73 °C at the endpoints. The scanout buffer was
busy in 497 of 3,446 samples over eight seconds. This measures pending
display operations. Total GPU utilization and fan RPM were unavailable.
The X12 was plugged in with a full battery.

The standalone Iris Xe regression test passed all 10,087,704 reference
pixels. In `vulkan_compositor_test --direct-bench`, an offscreen 24×16 edit
under a blurred 1600×1000 window took 2.905 ms median for the full draw
and 0.872 ms with the cropped update, including the new comparison. The
95th percentiles were 4.655 ms and 1.136 ms over 38 samples per path.
The benchmark excludes presentation and checks the edited pixels against
the full draw.

After rebooting with `d2cec79f50`, the X12 logged direct Iris Xe frames.
With Summit closed, eight four-second samples averaged 0.4% system CPU and
0.1% in app_server. The scanout buffer was busy in one of 3,304 samples.
The core thermal device read 58–59 °C. Repeat the original workload with
Summit running to assess the effect on heat and fan activity.

### Translucent Terminal on the X12

At 150% scale and 80% background opacity, scroll a full-screen Terminal
with identical lines and a counter at the right. Hide the cursor and let
the screen fill before sampling. Capture a fixed area of the repeated
text excluding the counter using `BScreen::ReadDeviceBitmap()`. Keep the
desktop behind the text static. Save the following as a script and run it
in a test shell.

```sh
printf '\033[?25l\033[2J'
trap "printf '\033[?25h'" EXIT
i=0
while [ "$i" -lt 1500 ]; do
    printf 'Regular: abcdefg 123456789  Mmm   4 \033[1mBold: abcdefg Mmm\033[0m  %d\n' "$i"
    i=$((i + 1))
    sleep 0.012
done
```

Before the direct bitmap change, one of 185 samples exposed the blurred
desktop across the text area. After the change, the green channel of a
570×165 crop stayed identical across 185 samples in automatic mode and
another 185 with OpenGL forced. The two reference images differed by at
most one level per channel. A windowed software redraw also stayed stable
for 145 samples. These checks exercise scrolling and repeated redraws.
They did not reproduce an intermittent change in stroke weight.

### Terminal renderer compatibility

Install Terminal and Terminal-OpenGL together. Check the executable and
add-on paths with `listimage` when a user has an extra Terminal installed.
The GPU and software renderers can alternate as the workload changes.

On the Framework Desktop, a pre-compositor Terminal launched by the
Deskbar loaded the trial system add-on. The new frame layout placed
`backgroundAlpha` at the old offset of `defaultBackground`. With a
#080808 background, the shader received 8/255 opacity and the opaque
window displayed the resulting RGB values directly. This made faint
glyph edges bright. A coverage ramp on the Radeon reproduced the 77
white-text levels and 62 gray-text levels in the affected sample.
Explicit cell backgrounds bypass this opacity setting.

The add-on now exports `create_terminal_renderer_v2`. A mismatched pair
cannot resolve the required entry point and Terminal falls back to its
software renderer. With a matching pair, run
`GLStressTest /path/to/Terminal-OpenGL 1024 768 80`. It checks for the
obsolete symbol and verifies that a white glyph with coverage 1/255 on
opaque #080808 produces #090909. The check and 80 frames passed on the
Radeon 8060S and Intel Iris Xe. The new Terminal also rejected the
unversioned add-on in an isolated probe on the Framework.

### Framework Desktop

The Radeon 8060S (RADV GFX1151) drove three 3840×2160 displays at 60 Hz
and 175% scale. The virtual mode was 11519×2160. The KMS allocation was
11520×2160 with a 46,080-byte pitch. With the original desktop running,
`vulkan_scanout_test` drew a 1400×1050 device-pixel direct window. Each
run checked 1,421,000 samples over 35 frames, plus 65 isolated pixels and
65 untouched gaps. The times below exclude retrace and verification.

| Logical origin | Placement | Median render | Median present | Median combined | Combined p95 |
| --- | --- | ---: | ---: | ---: | ---: |
| 100, 100 | Left | 0.490 ms | 0.319 ms | 0.812 ms | 0.846 ms |
| 2294, 100 | Center | 0.470 ms | 0.304 ms | 0.772 ms | 0.800 ms |
| 4488, 100 | Right | 0.486 ms | 0.308 ms | 0.792 ms | 0.821 ms |
| 1794, 100 | Across left and center | 0.481 ms | 0.307 ms | 0.794 ms | 0.825 ms |

The test writes clipped rectangles into the shared framebuffer. It can
exercise both sides of a seam even though app_server uses the buffered
path for spanning updates. RADV matched all 10,087,704 reference pixels.
Its 1×20 edit also dropped from 1,280 to 80 bytes. Tracked comparison and
staging ran below the timer resolution in the median sample. After the
source budget change, all four placements passed again with combined
medians of 0.818–0.847 ms.

**Live desktop, 22 December 2026.** After restarting with `faa94b2429`,
app_server logged direct Vulkan presentation on RADV. All three panels
retained 175% scaling. A temporary test repainted a 420×300 logical window
five times at each of four positions. After each repaint it queried the
last Vulkan presentation and sampled 180 interior points in a device-size
screen capture. On a separate workspace, both runs returned 20 correct
captures each. Both sampled direct presentation 4/5 times on the left
panel, 4/5 in the center and 5/5 on the right. All five updates spanning
the left and center panels used buffered presentation in each run.

On the original workspace four of the first five left-panel captures
missed the expected color during startup. All 40 captures on two later
runs matched. With Summit open, those later runs reported buffered Vulkan
at every sample, even for a window inside one panel. The backend query
is desktop-wide. The controlled test below reproduces the delay with
a single idle direct client on an otherwise quiet workspace.

The direct clipping test saw 122 connections, 115 matching captures and
the direct write. A panel-sized variant of the transition test observed
intermediate minimize and restore frames and two windows expanding together
on Show All. The full-desktop workspace slide exceeds the snapshot limit.
An eight-second sample with Summit open reported 0.8% total CPU. Check
sustained frame pacing separately from these functional tests.

### X399 workstation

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

## Event-to-display-buffer measurements on 22 December 2026

Run `compositor_latency_test` with the display awake and the test window
unobscured. It posts synthetic messages only to its own window. Each
message updates a cell-sized marker, redraws a 256×106 view with four
lines of text, or moves the window by 16 logical pixels. The test reads
one pixel from a read-only mapping of the published i915 or AMD display
buffer every 200 microseconds plus scheduling delay. It checks the display
generation after each group. Arrival intervals vary relative to retrace.
Four warm-ups precede 64 measured events per group, one event at a time.

The table reports milliseconds from posting the event to observing the
marker. It includes the application queue, drawing and presentation. It
excludes physical input, input_server, scan position and panel response.
The installed compositor stayed in place. These figures characterize the
running desktop and do not measure the effect of the recovery patch.

| System and workload | Median | p95 | Maximum |
| --- | ---: | ---: | ---: |
| Framework, cell update | 26.10 | 32.71 | 34.25 |
| Framework, scroll redraw | 25.58 | 32.81 | 37.38 |
| Framework, window move | 24.15 | 31.90 | 33.63 |
| X12, cell update | 10.09 | 19.80 | 34.68 |
| X12, scroll redraw | 9.77 | 17.33 | 23.10 |
| X12, window move | 10.36 | 23.64 | 28.55 |
| X12 repeat, cell update | 9.56 | 17.14 | 21.54 |
| X12 repeat, scroll redraw | 9.95 | 17.50 | 27.95 |
| X12 repeat, window move | 10.16 | 20.20 | 25.21 |

The Framework ran three displays at 175% scale. The X12 ran its internal
1920×1280 display at 60 Hz and 150% scale. Both X12 runs had medians below
one refresh interval for all three workloads. The 95th percentiles exceeded
one interval in both runs. The different display configurations and
installed builds prevent attributing the gap between machines to the GPU
alone.

In QEMU, `compositor_latency_test --capture` verified all three workloads
at 100% and 150%. Capture forces a flush, so that mode intentionally
reports no latency.

### Framework Desktop with an idle direct window

On the 4608 prototype (`bfd8f7da1a`), a queued window update included
all visible direct windows in the redraw. It also kept direct polling in
its active period. An empty poll could block on retrace while a new event
arrived. A direct client on another panel additionally forced buffered
presentation because the resulting damage covered multiple outputs.

The test ran on a separate workspace with the same three 4K outputs and
the same benchmark executable before and after installing app_server
`b403a1dcdb`. Run `compositor_latency_test` with no arguments, then with
`--peer 2330` and `--peer 550`. These place a stationary 1280×800 logical
BDirectWindow on the center or left panel respectively. The test window
stays on the left. Each row covers 64 samples per build in milliseconds.

| Idle peer | Update | Median before | Median after | p95 before | p95 after |
| --- | --- | ---: | ---: | ---: | ---: |
| None | cell update | 9.10 | 8.99 | 19.12 | 21.81 |
| None | scroll redraw | 9.70 | 10.60 | 17.56 | 20.18 |
| None | window move | 10.01 | 10.12 | 22.01 | 24.49 |
| Center | cell update | 25.72 | 10.67 | 32.82 | 26.67 |
| Center | scroll redraw | 25.88 | 11.12 | 33.07 | 23.86 |
| Center | window move | 25.30 | 10.84 | 32.48 | 20.67 |
| Left | cell update | 25.37 | 11.18 | 32.53 | 24.10 |
| Left | scroll redraw | 25.42 | 10.60 | 33.03 | 27.68 |
| Left | window move | 25.34 | 11.17 | 32.26 | 19.87 |

An idle peer cost about one extra refresh interval even on the same
panel. Median latency with the peer dropped by 14–15 ms. In the control
without the peer, medians changed by less than 1 ms and p95 increased
by 2–3 ms in this run. A second run on the new build measured medians
of 10.70–11.42 ms with an idle peer and 9.86–10.65 ms without it.
The comparison includes the other app_server changes between builds,
including visible-region polling and recovery.

### Framework Desktop with Summit running

On the regular workspace, `--x 48`, `--x 2242` and `--x 4436` put the
test window on each display in turn. Values are median milliseconds
before → after. Summit was running on both boots. Background activity
and window contents varied.

| Panel | Cell update | Scroll redraw | Window move |
| --- | ---: | ---: | ---: |
| Left | 26.10 → 18.78 | 25.58 → 18.12 | 24.15 → 19.41 |
| Center | 22.07 → 20.70 | 22.61 → 17.32 | 25.20 → 16.36 |
| Right | 24.24 → 16.16 | 25.05 → 24.58 | 25.46 → 24.34 |

A separate timing probe sampled the compositor thread and queried the
hardware scan timing after each marker appeared. It assigned each marker
to the nearest refresh boundary, including buffered copies that begin
just before the scan. Across 32 events per workload per panel, markers
near the first boundary after posting increased from 20/288 to 110/288.
On the new build, 172/288 still landed near the second and 6/288 near
the third. For the 159 new samples that began with the compositor waiting
on its wake semaphore and reached a retrace wait, the median time from
leaving the wake wait to entering the first retrace wait was about 6 ms
on each panel. The following measurements isolate the cost of comparing
window buffers.

After reboot the server matched the staged binary and logged direct
Vulkan frames. All 20 captures passed across the three panels and the
left/center seam. The five spanning updates all used buffered presentation.
The clipping test saw the direct write and 117 matching captures in 120
attempts during resize. QEMU passed the capture workload, resize, clipping
and transitions at both scales on the CPU path.

### Direct-window comparison on the Framework

With Summit running, `profile -a -f -i 500 -s 10 compositor_latency_test`
on `b403a1dcdb` found `memcmp` in 2,974 of 3,169 CPU samples of the
compositor thread (93.85%). The profile measures scheduled CPU time.
It excludes most time asleep waiting for retrace or GPU completion.

In `c4abc4d20f`, x86-64 with AVX2 compares 256 bytes per iteration and
uses the ordinary comparison for the remaining bytes. Other CPUs keep
the ordinary comparison. On integrated RADV with AVX2, a large visible
rectangle can also use up to three existing drawing helpers. Each
participant needs at least 1,572,864 pixels and 256 rows. Two bands per
participant let a worker take another band if it finishes early. All
comparisons finish before the compositor merges the changed bounds and
updates the upload cache. Missing baselines still request a full refresh.
Polls without queued damage after 250 ms of direct inactivity stay serial.

Run `vulkan_compositor_test --scan-bench` to compare two unchanged
3600×2000 surfaces in a 11520-pixel stride against the Vulkan upload
cache. The benchmark alternates one thread and four threads with a
barrier between scans. It omits composition, presentation and retrace.
The table shows the median of five runs of 40 scans per setting on the
Radeon 8060S, in milliseconds. The reference uses the same test driver
with the previous VulkanCompositor source. Process CPU includes all workers.

| Comparison | Threads | Median elapsed | p95 elapsed | Median process CPU |
| --- | ---: | ---: | ---: | ---: |
| Previous | 1 | 4.613 | 5.164 | 4.615 |
| Previous | 4 | 1.693 | 2.047 | 6.128 |
| AVX2 | 1 | 2.628 | 2.819 | 2.635 |
| AVX2 | 4 | 1.219 | 1.344 | 4.428 |

The parallel result varied with system load. Median process CPU ranged
from 3.588 to 5.905 ms across runs. On the X12 the same synthetic workload
took 4.605 ms of process CPU with one AVX2 thread and 7.327 ms with four.
The Intel path therefore keeps one thread. Its normal internal display
also falls below the threshold for two workers.

### Live Framework validation after the scan change

The running `app_server` matched `c4abc4d20f` after one restart. All three
4K displays retained 175% scaling at 60 Hz. Summit was reopened and had
two screen-layout buffers with the same allocated and resident sizes as
before. Page contents and background work were uncontrolled. An additional
profile found the AVX2 comparison on the main thread and on all seven
members of the helper pool over time. Each scan uses at most three helpers.

The timing probe described above found 47 samples starting on the wake
semaphore and reaching a retrace wait just before the restart, and 183
afterwards. The table gives median milliseconds from leaving the wake
wait to entering the first retrace wait. The intervals include polling,
frame preparation and scheduling. They vary with the scene, as seen in
the earlier 6 ms measurements on the same previous build.

| Panel | Before | After |
| --- | ---: | ---: |
| Left | 3.48 | 2.04 |
| Center | 3.42 | 2.05 |
| Right | 3.57 | 2.45 |

Across all probe events, the number of markers nearest the first refresh
boundary rose from 45/288 to 158/288. The new build still had 128 near
the second boundary and two near the third. A separate run used the same
unmodified latency test binary on both boots. Values are median
milliseconds before → after, 64 events per cell on each boot.

| Panel | Cell update | Scroll redraw | Window move |
| --- | ---: | ---: | ---: |
| Left | 23.55 → 12.38 | 24.94 → 15.09 | 25.65 → 22.96 |
| Center | 21.10 → 21.09 | 24.25 → 22.61 | 24.28 → 13.05 |
| Right | 24.61 → 20.26 | 25.27 → 18.67 | 25.35 → 14.02 |

Latency remained variable. A repeat on the left measured 20.95, 19.00
and 20.39 ms. On a separate workspace with one idle direct peer the
medians were 9.49–10.78 ms. The clipping test saw the direct write and
117 matching captures in 120 attempts during resize. All 20 placement
captures matched, including five buffered presentations across the seam.

With Summit updating, the compositor and its helpers together used 9.949
CPU seconds over 24 seconds without the benchmark, about 1.3% of 32
logical CPUs. An earlier eight-second sample used 4.151 CPU seconds
(1.6%). These are thread CPU counters, excluding other app_server threads
and GPU work. No matched pre-restart sample of all workers was collected.
The offscreen timings do not establish desktop power savings.

The new scan tests passed on Radeon, Iris Xe and llvmpipe. QEMU exercised
the CPU compositor at 100% and 150% with the latency capture workload,
resize, clipping and transitions. Both x86-64 and arm64 built.

### Framework Desktop with Summit reporting changed regions

Summit already receives changed rectangles in WebKit's shared frames.
It rounds them out to logical coordinates and draws through the view.
Previously Summit also registered a direct window. The server still had
to look for writes outside those view updates. With the Game Kit option
above, that window adds no direct area and needs no comparison. Desktop
composition and presentation into the AMD display buffer still use Vulkan.
The browser's shared frames can require GPU readback.

For a controlled comparison on 22 December, two builds from Summit
`73b9fc99` differed only in BrowserWindow. Both loaded the same private
Game Kit and installed WebKit on the Framework at 175%. Both used
`SUMMIT_DIRECT_PRESENT=flag` to keep WebKit on shared frames while the
older browser registered direct access. This isolates the cost of the
connection. It does not compare against WebKit drawing straight to the
physical display, which would bypass the window compositor.

The local page alternated two colors every 50 ms, first on a 48 × 36 CSS
pixel rectangle, then over the page with a fixed reference patch. WebKit
reported 87 × 63 and 1962 × 942 device pixels respectively. Each pair ran
on a separate workspace for six seconds per build after three seconds of
warmup, then repeated in reverse order. CPU times below sum user and
kernel time on the compositor thread and its seven helpers. They exclude
other server threads, the browser and GPU work.

| Update | Before (ms) | With Summit `fdf68296` (ms) | Mean reduction |
| --- | ---: | ---: | ---: |
| Small rectangle | 214.2, 212.4 | 5.7, 5.3 | 97% |
| Whole page | 222.9, 235.6 | 62.2, 57.9 | 74% |

Across all live app_server threads, mean CPU time fell from 281 to 218 ms
for small updates and from 347 to 214 ms for whole pages. These snapshots
also include other desktop activity and can miss short-lived threads.
They do not measure power savings.

Each run logged 116 presentations and 115 or 116 visible color changes.
A read-only display buffer probe sampled the animated pixel and a fixed
background pixel every 5 ms. Across 9,568 samples, both were always in the
expected color sets. Vulkan was active throughout the eight start checks.
Seven reported a direct last frame, one a buffered frame at the start of
a whole-page trial. The probe did not check every frame's presentation mode.

With the presentation override removed, the new browser also showed all
58 changes in three seconds with both the new and installed Game Kits.
Only the installed library allocated a direct connection. The clipping
test passed on the Framework and in x86-64 QEMU at 100% and 150%. Both
Game Kit and the test built for arm64. Native ARM browser performance remains untested.

### X12 Detachable with the Summit change

On 22 December the Intel X12 was running build 4605 with its existing
prototype app_server, 1920 × 1280 at 60 Hz and 150% scale. These tests
used the same two Summit builds and private Game Kit as on the Framework.
The older browser used `SUMMIT_DIRECT_PRESENT=flag` to isolate the cost
of registering the direct window. The revised browser used its default
settings. Both drew WebKit's shared frames. Each run used a separate
profile on a second workspace with a 1121 × 681 logical window.
The installed browser was closed. No packages changed.

Each workload ran twice per build, reversing the order for the second
pair. The eight-second samples started three seconds after launch with
WebKit frame logging on. CPU time sums the compositor thread and its
seven helpers. System CPU is the fraction of all logical processors in
use, including Summit, background tasks and the probe. The values are
means across the two runs.

| Workload | Compositor CPU before → after (ms) | All app_server CPU before → after (ms) | System CPU before → after |
| --- | ---: | ---: | ---: |
| Static local page | 382 → 2 | 413 → 61 | 1.44% → 1.40% |
| Small update every 50 ms | 461 → 15 | 508 → 232 | 2.70% → 2.06% |
| Scripted scrolling | 671 → 586 | 958 → 876 | 5.22% → 5.07% |
| 720p VP8 video at 30 fps | 500 → 208 | 659 → 395 | 4.23% → 3.90% |

All 16 runs started with Vulkan active and the last desktop frame direct.
WebKit reported 192 × 186 device pixels of damage for the small update
and 1682 × 807 for the scrolling and video pages. Scrolling moved eight
CSS pixels per animation tick over alternating 32-pixel bands. The probe
saw 120 band changes per run, consistent with 60 frames/s. The muted local
video alternated a black and white marker every frame. The probe saw
240 changes in each baseline sample and 239 and 240 after the change.
The longest observed interval between video changes rose from 54 to 66 ms.
This small test cannot establish that frame pacing improved.

The read-only display probe checked both the marker and a static patch
roughly every 5 ms. Across 26,052 samples neither point had an unexpected
color. The fraction of samples with a busy i915 display buffer fell from
11.1% to 8.2% for scrolling and from 6.2% to 3.8% for video. The separate
direct clipping and view redraw tests also passed on Intel.

**Settled idle.** A longer run reopened each static profile without frame
logging. Between roughly 8 and 21 seconds after launch, each browser
process used about 2.13 CPU seconds. Both logged Safe Browsing list
updates. These temporary executables carried minimal resources and both
reported an unavailable built-in query filter. Startup costs may differ
from packaged Summit.

Over the final two eight-second intervals per build (about 21–37 seconds
after launch), system CPU averaged 1.01% before and 0.45% after.
Compositor CPU over those 16 seconds fell from 750 to 3.93 ms. All
app_server threads together fell from 815 to 116 ms. The browser process
used less than 8 ms in each case. The thermal sensor read 49 °C and 46 °C
at the end of the respective runs. Earlier short runs reached 79 °C.
The desktop remained on AC. Total GPU use, power and fan speed were
unavailable. A single pair in this order cannot establish a thermal benefit.

On the original workspace, with other applications open and Summit closed,
two eight-second samples after the trials showed 2.6–2.7% system CPU.
The compositor used about 0.2% and the vertical blank flush thread about
0.8%. This workload differs from the separate workspace used above.
Check the frequency and size of buffered display updates independently.

## Shared window memory on Intel and AMD, 22 December 2026

On integrated Intel and single-node RADV devices with coherent host imports,
the Vulkan compositor can sample a normal window's backing pages directly.
The window must cover at least 65,536 pixels. The compositor tries the
window drawing lock without waiting for painters and holds it through
the fence. A busy window, a direct client, a failed import or a full
cache takes the existing staging path. Small desktop updates still use
the existing CPU path. Scaling and Overview retain their existing sources.

Each import uses a private clone of an app_server area. Resizing or closing
the window cannot invalidate the GPU address. The cache limits these
mappings to 16 areas and 128 MiB total. It releases unused mappings after
60 intervening Vulkan frames and checks for closed areas when idle.
A fence timeout quarantines the mappings along with the queue until the
worker confirms retirement. The direct frame log reports shared windows and
bytes staged, including any staged windows in a mixed frame.

Run `vulkan_compositor_test --shared` on a supported device. A second
Vulkan device writes a changing 1920×1080 window with a 2048-pixel pitch.
The benchmark times the consumer from Begin through fence completion,
including the source reservation on the shared path. Both paths exclude
producer time, display presentation and readback. Each range covers two
30-frame run means after warm-up. CPU time covers the calling thread.

| Machine | Staged CPU (ms) | Shared CPU (ms) | Staged elapsed (ms) | Shared elapsed (ms) |
| --- | ---: | ---: | ---: | ---: |
| X12 Iris Xe | 0.660–0.664 | 0.030–0.033 | 1.647–1.715 | 0.752–0.790 |
| Framework Radeon 8060S | 0.223–0.281 | 0.013–0.016 | 0.432–0.522 | 0.067–0.076 |

Staging transferred 8,294,400 bytes per changing frame and sharing
transferred zero through the upload cache. The shader still reads the
source and writes the composite. A separate pixel check covers alpha,
rounded corners, padded rows, mixed descriptors, stale slots, all 16
imports plus a staged window, and closing source areas before submission.
Both GPUs passed this check and the regular Vulkan suite.

In the initial Summit experiment, drawing the shared bitmap into the
window still went through app_server's painter. Repeat the
desktop test with the rebuilt browser and app_server together before
drawing conclusions about scroll latency, power or fan activity.

### Live shared windows on the X12

On 22 December 2026 the X12 ran build 4605, first with app_server
`0a52b51cb0`, then with `3b02f51568` after one restart. Only the server
binary changed in the test package. The eDP panel stayed at 1920 × 1280,
60 Hz and 150% scale. Direct Vulkan frames 600 and 1200 each reported
one shared window and zero bytes uploaded.

Both sets used the same private Summit `fdf68296`, Game Kit and installed
WebKit, with fresh profiles on workspace 2. The experimental pinned
WebKit producer was off. Each 1121 × 681 window ran for three seconds
before sampling for eight seconds. Scrolling values average two runs
per server. The other workloads ran once each. Compositor CPU sums
the main thread and seven helpers and is included in app_server CPU.

| Page | Compositor CPU before → after (ms) | All app_server CPU before → after (ms) |
| --- | ---: | ---: |
| Static | 2.16 → 2.38 | 58 → 66 |
| Scripted scroll | 533 → 126 | 826 → 411 |
| 720p VP8 video | 205 → 52 | 388 → 234 |
| Small update every 50 ms | 15.1 → 14.6 | 218 → 168 |

Scrolling produced 480–481 presents per sample and 120 visible band
changes in all four runs. Video produced 241 and 240 presents with
240 and 239 marker changes respectively. Both sampled colors were
in range across 16,308 display samples. The fraction of samples with
the display buffer busy went from 7.75% to 8.24% for scroll and 3.92%
to 4.60% for video. This measures one buffer only. The installed
Summit was also open on workspace 1 before the restart and closed
afterward, so system load and temperature are confounded.

After the restart, the marker latency, clipping, resize and transition
tests passed, including interrupted workspace changes and Show All.
The direct clipping test matched 102 of 120 captures twice while the
window was opening. With an extra 400 ms after showing the window
both runs matched all 120 captures. After cleanup the desktop was
99.5% idle over eight seconds. Longer tests with matching background
applications are needed to assess power and fan behavior.

### Live shared windows on the Framework Desktop

On 23 December 2026 the Radeon 8060S ran build 4608 on three 3840 × 2160
displays at 175%. The same Summit and Game Kit experiment as on the X12
used the installed WebKit before and after replacing app_server
`c4abc4d20f` with `3b02f51568`. Direct Vulkan frames 600 and 1200 each
reported one shared window and zero upload bytes. Times are CPU milliseconds
per eight seconds, including all eight compositor workers in both columns.

| Page | Compositor CPU before → after (ms) | All app_server CPU before → after (ms) |
| --- | ---: | ---: |
| Scripted scroll, mean of two | 464 → 72 | 831 → 358 |
| 720p VP8 video | 160 → 34 | 412 → 238 |
| Small update every 50 ms | 12.8 → 12.7 | 307 → 211 |

Each scroll run recorded 482 presents and 119–120 band changes. Both
video runs had 240 presents and 239 changes. The marker and reference
colors matched at all 13,218 samples of active pages. The first static
run after boot started with a grey reference pixel and missed the expected
color on 70 of 1,652 samples. Two subsequent static runs had zero misses
in 3,297 samples and took 1.86 and 4.38 ms of compositor CPU, compared
with 1.97 ms before reboot. The original workspace had more applications
open before the restart. Treat whole-server differences with caution.
These trials measure CPU time and sampled output, with no power readings.

On each panel and across the left seam, 64 updates per operation reached
the published buffer in 9.1–11.1 ms median and 20.2–22.9 ms p95 for cell
updates, scrolling and moving. Resizes through 12,288 pixels passed, as
did all 120 direct clip captures after allowing 400 ms to open. Three
runs of the transition test observed minimize, restore and simultaneous
Show All animation, plus correct workspace endpoints and interruption.
The full desktop exceeds the 32 MiB snapshot budget, so workspace slides
are disabled. QEMU also checked intermediate workspace frames.

## GPU bitmap copies on the X12, 23 December 2026

The last copy from a shared browser bitmap into an ordinary window can
run on the GPU. This still moves pixels. A row-oriented compute shader
uses private app_server mappings of the two areas, with independent
pitches and origins. The caller waits for the fence so the producer can
reuse its bitmap after Sync. The normal compositor can sample the resulting
window directly, including when the window is translucent.

This path requires B_OP_COPY, a draw that lands one to one on the window's
pixels (until 24 December 2026 only B_DEVICE_PIXEL_BITMAP and no other option;
now B_FILTER_BITMAP_BILINEAR and B_WAIT_FOR_RETRACE too, or no option at all), an
RGB32 or RGBA32 source at area offset zero, an identity view transform,
no mask, and one clipped rectangle of at least 786,432 device pixels.
Painter handles smaller draws, holes, direct screen layouts, unavailable
imports and contention. The server tries the window write lock and the
compositor lock without waiting for either. Existing import limits apply.
Window allocations above 32 MiB use Painter. Before the first copy the
desktop reserves one unpopulated 32 MiB recovery area. If a submitted
copy times out, the window switches to that area, preserving pixels outside
the destination and letting Painter redo the draw. The old mapping stays
with the failed queue. A real hardware timeout remains untested.

### Copy cost and presentation

The X12 ran build 4624 at 1920 × 1280, 60 Hz and 150% scale with Intel
Iris Xe and direct Vulkan presentation. In `vulkan_compositor_test --bitmap`,
a 1681 × 945 copy took 0.314 ms of calling-thread CPU with memcpy and
0.021 ms with Vulkan. Elapsed time increased from 0.315 to 0.558 ms.
At 256 × 144 the GPU took 0.190 ms against 0.005 ms for memcpy.

On the live desktop, `compositor_bitmap_copy_test` alternated the colors
of a padded, cropped 1680 × 975 bitmap. Each run used two CPU controls
bracketing two GPU-eligible batches, each with three warmups and 60
timed draws. The control adds the bilinear filtering flag, which Painter
ignores for device pixels. Across five runs, mean app_server CPU fell
from 0.346 to 0.116 ms per draw, including other server work. Mean time
through Sync increased from 0.355 to 0.499 ms. The test waits separately
for presentation and checks a clip with a hole. It also passed in QEMU
on the CPU path at 100% and 150%.

### Summit on the same boot

The private Summit build used a fresh profile on workspace 2 and the same
WebKit with pinned targets enabled for every run. Both modes loaded a
private copy of libbe. A test switch added the same filtering flag to
device-pixel draws for the CPU control. The UI logged the override and
WebKit verified both 1682 × 807 targets. On the accelerated path the
server logged copies of that size during scrolling. The experiment used
a local page, three seconds of warm-up, eight seconds of measurement
and three runs per mode. The private browser, engine and test library
were confined to the test directory.

| Scripted scroll, mean per eight seconds | Painter | GPU eligible |
| --- | ---: | ---: |
| Total app_server CPU including compositor | 349 ms | 214 ms |
| Compositor thread and seven helpers | 109 ms | 89 ms |
| Browser UI CPU | 752 ms | 758 ms |
| WebProcess CPU | 766 ms | 751 ms |
| Whole-system CPU including probe | 3.88% | 3.72% |
| Samples with a busy display buffer | 8.41% | 8.36% |

All six runs reported 480–482 browser presents and 120 marker changes
in the published display buffer. No samples had incorrect colors at
either probe. The longest sampled interval between marker changes ranged
from 71 to 85 ms for Painter and 81 to 86 ms with GPU copies eligible.
These markers change every four scroll steps. The busy measurement polls
the scanout buffer and does not measure total GPU utilization. This test
establishes a reduction in server CPU, with no conclusion about power,
fan noise, or single-frame latency.

One paired 720p VP8 playback run gave 207 → 132 ms of server CPU per
eight seconds. Both runs logged 241 presents, with 239 and 240 marker
changes and no incorrect samples. The desktop also passed resize, direct
clipping after the opening transition, interrupted workspace transitions
and simultaneous Show All. Median event-to-buffer times over 64 samples
were 9.44 ms for cell updates, 9.84 ms for scrolling and 9.72 ms for
window moves. After closing the test applications an eight-second idle
sample showed 0.5% total CPU. The display buffer was busy in zero of
3,298 samples. Repeat on AMD before considering integration.

### Incremental build check

The first build reused an old IntelScanout object in app_server after
VulkanCompositor changed layout. That object wrote the output mapping
eight bytes before the expected field and the compositor thread faulted
during warm-up. The standalone test had rebuilt both objects. The server
Jamfile now includes the compositor header directory, and warm-up checks
the mapped pointer before reading it. A dry run after touching
`VulkanCompositor.h` scheduled IntelScanout, VulkanCompositor, Compositor,
DesktopTransition and WindowOverview. The clean server objects passed the
standalone GPU tests when linked directly into the test executable. The
corrected server started successfully on the X12 and produced the results
above.

## Idle GPU memory reclamation, 23 December 2026

A desktop that stops drawing might never reach the next frame-based
eviction. Five seconds after a successful Vulkan frame or bitmap copy,
the compositor checks the cached mappings once. It releases imports
whose app_server areas have disappeared and keeps live ones. The existing
damage semaphore supplies the timeout. A polling direct window keeps its
normal cadence. CPU updates such as a blinking caret leave the deadline
alone. A failed or pending GPU submission prevents reclamation.

Overview and workspace transitions can temporarily need a large upload
buffer. When no direct client needs its previous pixels for comparison,
the idle check releases source allocations larger than 16 MiB, including
their discrete GPU mirrors. It discards cached offsets at the same time.
The next frame allocates for its own scene in 4 MiB increments and uploads
fresh pixels. This trades a possible first-frame allocation for lower
retained memory. The displayed image and scanout stay in place.

The regular Vulkan test on llvmpipe and the X12's Iris Xe reserved 32 MiB
of source capacity, released it, then used 4 MiB for a smaller frame.
These are allocation sizes, not a measurement of resident memory. The
test checked the previous output, a direct comparison, a simulated pending
fence and the redraw. On the X12, `--shared` released all 16 closed areas
without submitting another frame. The `--bitmap` test closed the server
mapping while keeping the producer area and destination window alive.

An isolated X12 timing harness used the compositor wait loop, real Haiku
semaphores and Vulkan buffers with simulated damage. Over seven seconds,
both a quiet desktop and half-second CPU updates triggered one cleanup
about 5.00 seconds after the GPU frame. With simulated direct polling
the check ran at 5.01 seconds and retained the comparison buffer.
The installed desktop stayed on the previous build. Test the full desktop
and AMD hardware before integration.

## Color and upload checks, 24 December 2026

On the Pi 4 at 3840×2160 and 200% scale, an appearance file containing
only compositor settings left all 39 palette entries unset. The Interface
Kit substituted light defaults. The server used the transparent marker
itself for drawing. A tab swatch read `#777477` instead of `#ffcb00`.
Resolving missing entries and saved markers when loading the active
palette keeps the server and clients in agreement. Explicit colors take
precedence over the defaults.

Run `compositor_palette_test` on an unobscured desktop. It compares
nine high colors, nine tinted low colors and the view background with
`ui_color()`. All 19 samples failed on the original Pi desktop and
passed after applying the missing defaults through the settings API,
with direct GLES still active. The private V3D test also matched all
262,144 pixels across light and dark panel backgrounds, two window
opacities and every combination of input red and pixel alpha.

The patched server passed the swatches in x86_64 and Pi 4 QEMU using
the original compositor-only settings. Wait until the desktop has drawn
before running the test. An early emulated Pi run captured only the
window background. The x86_64 tests also passed with a partial dark
palette and after switching to 150% scale.

With Summit open on that desktop, two runs of 40 translucent window
moves took 85.46 and 88.31 ms median. Cell, scroll and move medians
were 56–61 ms in the 64-sample latency test. These runs include other
desktop activity. Investigate the cost of polling a large direct window
separately before attributing that latency to V3D.

On the GTX 1070, a tracked 1×20 edit on a 1920×1280 surface fell from
30,784 bytes to 80 bytes per frame in `--blur-bench`. With a full
comparison the same edit fell from 31,744 to 1,280 bytes. The Radeon
8060S also reported 80 and 1,280 bytes respectively. `--bench` now
changes every pixel for its full-layer workload so sparse transfers
no longer invalidate its full-upload check. On the Radeon, GTX 1070
and Pi V3D the Vulkan test matched 10,087,704 reference pixels each.

## Direct polling and workspace slides, 25 December 2026

On a Pi 4 at 3840×2160, 60 Hz and 200% scale, a trace with Summit open
showed polls spending 24–35 ms checking a large, mostly quiet direct
window. Repainting the remaining edge rectangles often took only 30 µs.
A workspace slide spent another 20–47 ms moving the incoming strip and
copying the outgoing snapshot in a separate pass.

The buffered compositor now skips comparisons inside queued damage.
Pixels exposed by a move will be repainted and the old contents of those
pixels cannot establish that the underlying client drew. Outside the queued
area, compare opaque pixels with the refreshed display mirror using the
same clipped row comparison as the Vulkan source cache. Keep checking
through translucent layers at the active rate. Conservative edge repaints
alone no longer restart the 250 ms activity timer. A queued redraw can take
priority over a quiet poll for one additional refresh. Further redraws
cannot keep extending that deadline. Synchronous captures still poll.

Run `vulkan_compositor_test --mirror-bench` for 40 comparisons of a
3600×2000 rectangle in two 3840-pixel strides, alternating one and four
readers. This mode needs no Vulkan device. Times below are medians in ms.
The CPU column includes all threads.

| Host | One reader | Four readers | CPU, one / four |
| --- | ---: | ---: | ---: |
| Pi 4 | 21.51 | 24.17 | 21.51 / 93.89 |
| Framework Desktop, Radeon 8060S | 1.53 | 0.58 | 1.54 / 1.97 |
| X399, GTX 1070 | 3.57 | 1.56 | 3.58 / 6.10 |
| ThinkPad X12, Iris Xe | 2.62 | 1.62 | 2.62 / 5.50 |

The mirror scan stays serial. Vulkan retains its existing device-specific
worker choices. The four devices each matched 10,087,704 reference pixels,
including translated strips. The padded mirror and upload comparisons
agreed on unaligned clips and edits spanning worker boundaries.

CPU workspace slides now draw incoming layers at their translated positions
and copy the outgoing snapshot in the same destination bands. Each frame
advances the 210 ms slide by up to 70 ms. When 315 ms have elapsed,
the compositor goes straight to the destination. Run
`compositor_transition_test --vertical` on a desktop with two or more
workspace rows. Add `--rpi-display` on the Pi. The display test counts
samples, which can include repeated frames.

The Pi 4 ran build 4629 with the updated app_server, direct GLES and
the same HDMI mode throughout. The baseline used an instrumented server
from `e9674c11c4`. The timed runs post one event at a time and wait for
its pixels in the display buffer. Times are milliseconds from posting to
visible pixels. They include scheduling and presentation, so they do
not measure sustained frame rate. The background workload was a restored
Summit session with a large direct window. Its activity can vary.

| Workload | Baseline median with Summit | New median with Summit | New p95 with Summit | New median without Summit |
| --- | ---: | ---: | ---: | ---: |
| Translucent move, two sets of 40 | 87.41 / 85.61 | 25.56 / 25.53 | 59.28 / 59.29 | 25.23 |
| Cell update, 64 | 60.43 | 15.21 | 52.11 | 9.41 |
| Scroll redraw, 64 | 56.17 | 21.25 | 61.99 | 11.60 |
| Small window move, 64 | 56.20 | 15.00 | 51.54 | 10.89 |

The 33 ms target holds for the medians. A full comparison can still
delay a frame. The 16.7 ms target remains out of reach for the larger
moves. The translucent test moved a 401×301 logical window between two
positions 200 units apart over an opaque window. It checked the blended
and exposed pixels, then verified native and logical captures. Use
`compositor_latency_test` for the other three workloads.

The Pi 4 passed all four quiet desktop runs of minimize, restore,
workspace switching, interruption and Show All, two per axis. All 120
direct clip captures matched with Summit open. Idle writes before,
under and after a translucent overlay, UI colors and both GLES pitches
also passed. With Summit open, transitions still sometimes missed
motion samples or had different pixel counts at the 750 ms endpoint.
This also happened on the baseline. Two additional checks, one per
axis, saw part of the old workspace at 750 ms. The sampled window
pixels matched on both checks 600 ms later. The busy desktop still
needs work on the delay between requesting a switch and seeing it
finish.

Both architectures built. QEMU on arm64 and x86-64 sometimes missed
intermediate samples while showing the expected final pixels. Reruns
passed both axes, including 150% scale on x86-64.

### X12 follow-up and display buffer tests, 25 December 2026

The X12 ran build 4860 on its internal 1920×1280 panel at 60 Hz and
150% scale. The installed server logged direct Vulkan frames on Iris Xe.
It predates the polling and slide changes above. The standalone Vulkan
test used the new code. A tracked 1×20 edit uploaded 80 bytes, compared
with 1,280 bytes for a full comparison. Two shared 1080p runs uploaded
zero bytes per frame and took 1.62 and 1.77 ms, compared with 2.92 and
3.62 ms for staged uploads.

Run the following on an unobscured desktop. The display tests read the
published buffer on i915, amdgpu_kms or rpi_display. They skip with
status 77 when the mapping is unavailable. A change of buffer generation
invalidates the result. Reading a pixel from this buffer does not tell
us when the panel emitted light.

```sh
compositor_palette_test --display
compositor_direct_clip_test --display
compositor_transition_test --display
compositor_transition_test --display --vertical
compositor_latency_test
compositor_latency_test --small-peer 370
```

The X12, Framework Desktop and Pi 4 matched all 19 UI color samples,
including the menu background and active and inactive tab colors. Each
matched 120 direct clip captures and showed new direct writes before,
under and after a translucent window without a capture forcing a redraw.
The patch of solid color around the sampled pixel must cover the blur
filter's neighboring tiles. A smaller patch on the X12 mixed in the
surrounding color. Both axes of the X12 transition test passed with
display sampling and with ordinary captures.

With Summit open, the Pi 4 still missed the 750 ms endpoint on the
return trip along both axes. The sample contained 11,331 red points
instead of 11,473. The x86-64 QEMU run missed motion during a forward
slide and passed on a repeat. The arm64 QEMU smoke test passed palette,
capture and clipping but missed intermediate samples and some endpoint
counts on both axes.

The smaller peer is an idle 800×600 logical direct window. The usual
1280×800 peer would overlap the test window on the scaled X12. Each
cell below gives the median and p95 in ms for 64 events on the installed
desktop, from posting to the marker in the display buffer.

| X12 workload | Alone, run 1 | With peer, run 1 | With peer, run 2 | Alone, run 2 |
| --- | ---: | ---: | ---: | ---: |
| Cell update | 9.82 / 19.93 | 11.15 / 20.80 | 11.88 / 24.99 | 9.56 / 25.26 |
| Scroll redraw | 10.21 / 17.44 | 11.51 / 26.31 | 12.43 / 22.76 | 10.41 / 22.52 |
| Small window move | 10.38 / 19.36 | 11.47 / 22.11 | 11.50 / 24.21 | 9.24 / 17.25 |

On the X12, `compositor_tab_shadow_test` found 189 stale pixels in a
single row of the border after either lengthening or shortening a title.
x86-64 QEMU reproduced the same counts at 150% and 175%. The scaled
frame rings extended below the row invalidated by the title change.
Repainting through the inner edge of the adjacent border left zero
differences in QEMU at 100%, 125%, 150%, 175% and 200%. The X12 kept
its installed server throughout.

### Pi 4 with Summit and quiet Vulkan clients, 25 December 2026

On the Pi 4 at 3840×2160 and 200%, the December 22 Summit package
reported presenting 3548×1806 frames directly to the screen. A 42-pixel
strip of the red test window turned white without a compositor repaint.
Launching that browser with `SUMMIT_DIRECT_PRESENT=0` removed the strip.
This setting applies only to that launch. The browser still opens a
direct connection. [Summit e55a58c61](https://github.com/airos-works/summit/commit/e55a58c61c2d9dd116e532315f9bc718740ea155)
also opts out of the direct connection on composited desktops.

A trace showed one full 4K redraw holding the compositor for 283 ms.
The size limits above keep those frames on CPU while allowing smaller
moves over large windows to use GLES. The table shows p95 time in ms
from posting an event to observing the display buffer. The first
column used the previous server. The second added timing instrumentation
and disabled direct browser presentation. The last column gives the
range of three runs with the updated server and the same browser setting.
The browser change accounts for much of the improvement.

| Workload | Earlier server | Browser direct presentation off | Updated server, also off |
| --- | ---: | ---: | ---: |
| Translucent move, 40 events | 61.25 | 25.57 | 41.65–42.08 |
| Cell update, 64 events | 67.44 | 20.38 | 20.60–21.62 |
| Scroll redraw, 64 events | 56.60 | 30.40 | 21.57–27.89 |
| Small window move, 64 events | 50.48 | 27.61 | 20.14–23.81 |

The translucent move median was 25.31–25.42 ms. Its p95 exceeded the
33 ms goal and the single instrumented run with the browser workaround.
One scroll took 71.52 ms. Background activity varied. After the tests,
app_server used 6–38% of one core in three-second samples with Summit
open. These runs do not establish a power saving.

Both axes passed with Summit closed. With Summit open, six runs reached
the expected final pixels for all 12 workspace switches, six minimizes
and six restores by 750 ms. All six Show All checks passed. Four slides
and one restore missed intermediate samples. The title test found zero
stale pixels. The display palette, direct clip and both GLES pitches
passed, including 262,144 light and dark ramp samples. A separate host
comparison of the old scaling loop with 16 bands in reverse order
matched 2,048 randomized zooms.

Both architectures built. The x86-64 QEMU guest missed a forward slide
sample and passed both axes on a rerun. The arm64 guest passed palette,
capture and clipping but missed motion and failed Show All. The physical
Pi results above use display sampling, while QEMU uses screen captures.

On Iris Xe, Radeon 8060S and GTX 1070 the standalone Vulkan test matched
10,087,704 reference pixels per GPU. A separate probe with the compositor
polling logic and Vulkan source cache replayed 37 wakeups at 10 ms
intervals. It picked up a requested edit immediately, found an unrelated
write at the 50 ms deadline and resumed active polling. All three GPUs
matched 29 full scans and eight clipped scans. This probe used simulated
wake times and real GPU uploads.

In two runs of `vulkan_compositor_test --shared`, the 1080p producer
saved 8,294,400 uploaded bytes per frame on both integrated GPUs.
The test measures the producer and compositor sharing a surface.
These timings exclude desktop scheduling and retrace.

| Device | Staged, ms | Shared, ms | Staged thread CPU, ms | Shared thread CPU, ms |
| --- | ---: | ---: | ---: | ---: |
| X12 Iris Xe | 3.62 / 3.66 | 1.69 / 1.35 | 1.36 / 1.40 | 0.09 / 0.09 |
| Framework Radeon 8060S | 0.47 / 0.52 | 0.075 / 0.071 | 0.25 / 0.28 | 0.017 / 0.016 |

On the GTX 1070, the 4K cached VRAM benchmark including an offscreen
presentation copy took 9.83 and 12.81 ms median over 30 frames per run.
The X12 was on AC power during ten samples at 42 °C and 99.1–99.4%
CPU idle. This was the installed desktop. There is no battery discharge
comparison for the new code.

The installed servers on the X12 (150%) and Framework Desktop (three
4K displays at 175%) passed the display palette and direct clip tests,
including an unannounced write under a translucent window during repeated
repaints elsewhere. The X12 passed both slide directions. The Framework
desktop exceeded the snapshot limit and checked only the endpoints.
Their installed servers still showed 189 and 1,540 stale border pixels
respectively in the title test. Neither machine ran the replacement
server. The GTX 1070 checks ran offscreen.

## Resident crops and hardware regression runs, 25 December 2026

Run [compositor-regression.sh](../../tools/airos/compositor-regression.sh)
from the directory of test executables on an unobscured desktop. The
tests open windows and switch workspaces. For example, on a Pi 4 use
`sh compositor-regression.sh pi all 33`. Choose `vulkan` on Intel, AMD or
NVIDIA, `rock` for the RK3588 display, `gles` for a capture-only GLES
desktop, or `capture` in QEMU
without a supported display mapping. The optional groups are `gpu`,
`desktop`, `motion` and `idle`. The optional p95 limit in milliseconds
applies to every timed workload. The `gles` and `capture` modes use
screen captures without a latency budget. Exit 1 indicates a failure, 2 invalid
arguments and 77 unavailable coverage. Hardware runs check the active
backend before and after testing. An individual frame may still use
buffered presentation or CPU drawing.

Use the separate `effects` group to open a translucent window over a
two-color pattern and check team Overview. It sends Ctrl+Shift+F9 and
Escape to the input server and temporarily enables transparent blur.
Keep the test desktop otherwise idle. On GPU backends it requires a GPU
frame for both blur and Overview. Use `capture effects` to verify just the
pixels, including on older servers that lack the effect counters.

Run `compositor_latency_test --stream` with and without
`--small-peer 370` on a 60 Hz output. The test posts 120 updates per
workload at 60 Hz and samples the published buffer independently. A
colored ruler follows the trailing window edge during moves and resizes.
Check the visible count, the gaps between changes and the latency of
those changes. Long delays in posting events can also affect the counts.
These measurements stop at the framebuffer and exclude panel scanout.

For NVIDIA RM, set `BUILD_COMPOSITOR_TESTS=1` when running the
[accelerant build](../../src/add-ons/accelerants/nvidia_rm/build-cross.sh).
Use its five display clients with the other Jam-built tests. They sample
a duplicate of the published scanout object and check its identity after
measurement. The GTX 1070 workstation had no attached monitor. Its
buffered 1920×1080 results measure framebuffer publication only. The
installed Game Kit predates `B_NO_DIRECT_CONNECTION`. The direct clip
test failed with that library and passed with a matching build of
`libgame.so` in the test process's library path.

Each row below gives p95 milliseconds for three sets of 64 events, then
app_server CPU time as a percentage of one core over a three-second
interval. The peer is a static 800×600 logical direct window. It can
hide other direct pixels, particularly with Summit on the Pi.

| Display | Peer | Cell | Scroll | Move | CPU |
| --- | --- | ---: | ---: | ---: | ---: |
| Pi 4, 3840×2160, 200% | No | 21.98 | 28.23 | 21.59 | 36.90% |
| Pi 4 | Yes | 29.67 | 33.96 | 26.94 | 43.84% |
| X12 Iris Xe, 1920×1280, 150% | No | 17.04 | 24.73 | 19.00 | 0.60% |
| X12 | Yes | 20.50 | 18.90 | 17.32 | 1.86% |
| GTX 1070 NVK | No | 13.94 | 13.73 | 13.80 | 0.11% |
| GTX 1070 NVK | Yes | 13.81 | 13.88 | 13.97 | 0.29% |

The X12 used direct Vulkan presentation and was on AC power. There
was no discharge measurement. Its title resize test went from 189
wrong pixels to zero. Both Vulkan devices matched 10,087,704 reference
pixels and passed injected device loss, fence timeout and allocation
failure tests. No live device reset was forced. The Framework Desktop
remained on the earlier build. The live x86_64 tests preceded the
final guard against reversing slide progress when the focus changes.
The final guard ran on the Pi and in QEMU.

With the same Summit launch setting as above, the Pi's 40 translucent
moves went from 41.42 ms p95 on the previous server to 25.13–25.43 ms
in four runs with resident crops. The final server measured 25.84 ms.
One subsequent run of the older move probe missed the first overlay
before timing began. Two repeats passed at 25.59 and 25.94 ms p95.

The private GLES test checked both pitches, zero upload bytes for a
move, four for a one-pixel change, changed crop origins and all 262,144
color ramp pixels. A wide-to-tall resize sometimes left red and black
bands in a blue window. Copying through the bottom row of a 3840×2160
private buffer reproduced the stale rectangle on every tall pass.
Stopping one row earlier worked. Sending the last row separately in the
same request reduced failures from 63 to zero across 80 private copies
at ten heights and eight widths. With HDMI restored, 16 runs of the
expanded resize test passed all 80 sizes at 200%. Both the retained
pixel and the exposed area changed color. The display palette, title
shadow, direct clipping, minimize, restore and Show All tests passed.

With Summit visible, some horizontal and vertical slides reached the
correct endpoint without a sample containing both workspaces. One
return first showed the incoming window at 735 ms. Scrolling with the
extra direct window also missed the 33 ms target. Repeating the suite
after requesting that Summit minimize yielded 34.80 ms for that scroll
and one horizontal slide with no intermediate sample. The x86_64 QEMU run
passed both axes. ARM QEMU passed palette, capture, clipping and resize
but missed intermediate workspace frames.

On the ROCK 5 ITX, the installed arm64 build 3203 exposed no eligible
Vulkan device. Its 1080p desktop passed the palette, title and capture
workloads and drew the five resize shapes correctly. The memory check
failed because the server reported zero additional window buffer bytes.
The portable `vulkan_compositor_test --mirror-bench` verified padded
strides, unaligned clips and edits across worker bands without a GPU.
For 40 comparisons of 3600×2000 pixels the median fell from 5.43 ms
to 3.45 ms using four threads, while process CPU time rose from 5.43 to
13.38 ms. Quiet comparisons stay serial.

## Tiled GLES slides and retained resizing, 25 December 2026

The GLES renderer supports direct V3D presentation and buffered GLES
on the ROCK 5 ITX. The latter uses an ES 3 context with coherent
`GL_EXT_shader_framebuffer_fetch` and `GL_EXT_read_format_bgra`.
It reads damaged BGRA rectangles into the normal drawing buffer with
the destination row pitch. The existing display flush owns presentation.
Software Mesa renderers such as llvmpipe and softpipe are ineligible.

For a workspace slide, app_server assembles the outgoing snapshot once
from the window buffers. GLES samples that image in 512×512 tiles,
clipping the first upload to the visible part. The incoming workspace
uses translated window, corner and shadow coordinates. Large incoming
windows use a separate tile cache. A direct client can write without
invalidation, so its tiles are uploaded again each frame. For opaque
rectangles in stable buffers the renderer checks every pixel before
substituting a uniform clear for an upload. A workspace snapshot's
allocation is reusable for five seconds. Every switch repaints the
entire allocation. Display changes and memory pressure release it.
On a direct V3D desktop larger than 1920×1080, with slides enabled,
a minimize or close can also use this allocation. Reserve it when
the window crop covers at least three quarters of the desktop or a
spare is already available. Copy and sample only the window crop
at the desktop row pitch. The limit stays at one 8-megapixel buffer.

At up to 1920×1080 the GLES compositor can wait two refreshes for the
focused window to paint. On larger desktops it releases the locks between
attempts for up to 210 ms, or 315 ms if the buffer is still missing.
Direct V3D can use the first two waits to prepare outgoing tiles from
the immutable snapshot. Before drawing it checks incoming window locks.
A V3D slide can retry six times, with up to 15.75 ms of scheduled
delay outside the locks. Ordinary draws keep their four short retries.
A persistent conflict sends the frame to the CPU. If setup took 210
to just under 420 ms, start at the midpoint.
After a longer stall, go directly to the destination. When less than
a quarter of the previous step remains, draw the destination with its
normal decorations. An upload or presentation in progress can finish later.

Use `compositor-regression.sh pi busy` or the equivalent `rock` or
`vulkan` command on an unobscured, mapped desktop with effect counters.
It puts a tiled background on both workspaces and an extra window on
the first, then checks the image during and after both slide directions.
Each minimize, restore, forward slide, return slide and Show All must
record a GPU composition. The test reports CPU frames separately and
checks the interrupted switch. The stock effects group covers Overview
and blur. Synchronous tests use a strip through the middle of the moving
windows during the slide and check both endpoints on the full screen.

To require a GPU frame and **zero CPU slide frames** in each measured
direction, run `tools/airos/compositor-regression.sh pi busy 300` and
`tools/airos/compositor-regression.sh pi observer 300`. The optional
limit here is in milliseconds from the switch request to the first
sample containing both workspaces. The test polls the mapped display
with an 8 ms delay between samples. This measures neither a completed
flip nor a percentile. Other effects keep their usual GPU checks.
The equivalent test option is `--gpu-slide-ms 300`. It requires a
positive, finite number and a mapped display. The large stream test
returns 77 when the default 800×600 window cannot fit. Explicit invalid
placements still fail.

Window buffers track the upper-left intersection retained through all
resizes since the previous upload, including a shrink followed by growth.
A continuous revision history lets GLES retain the intersection, copy it
on the GPU when capacity changes and upload exposed strips and edits.
Vulkan keeps shared imports where available. For staged windows of at
least 65,536 pixels it can round both dimensions up to multiples of 64
when the frame fits. Within that allocation, one-pixel growth uploads
one row or column and shrinking needs no upload. Changed capacity, stale
history and eviction require revalidation. Direct clients continue to use
the original packed comparison layout.

Run `compositor_backend_test --stats` before and after a workload. The
counters for slide, scale, Overview and blur record CPU and GPU frames
separately. One frame can include several effects. GLES late completions
and successful context replacements have separate counters. These
counters accumulate for the life of the compositor. The original backend
flags still precede the optional statistics in the server reply. Older
servers without the statistics return test status 77.

* GPU and CPU counts measure compositions. A failed presentation can
  count once as a GPU composition and again as a CPU repair. The slide
  count includes GPU-rendered intermediate frames.
* Discarded presentations include cancelled pending frames and failed
  direct copies. This counter cannot measure what a physical panel missed.
* Last, mean and peak composition times exclude the retrace wait and
  direct presentation. The 16.67 ms threshold is a fixed 60 Hz reference.
* Owned bytes cover the renderer's main source and output allocations.
  Imported windows, scanout, driver overhead and CPU snapshots are excluded.
  Uploads count source transfers for successful GPU compositions. Mirror
  comparisons count the input bytes covered by buffered direct scans.
* CPU reasons include intentional small and oversized updates, unsupported
  effects, display restrictions, synchronous drawing, busy sources and
  failed render or present attempts.

After 250 ms without a detected write, buffered direct clients covering
at least 1,048,576 pixels alternate upper and lower comparisons. The
poll interval starts at 50 ms and increases to 100 ms after two quiet
seconds. An unannounced write can therefore wait two polls plus
scheduling time. Explicit invalidations, active writers and synchronous
captures keep full coverage. When only conservative edge damage remains
and the display thread already waits for retrace, a view update can
wake the compositor immediately. During idle polling on V3D, view
updates can join pending CPU copies instead of waiting through an
extra blank for a direct copy. The display clip test checks both halves
independently when a large enough window fits.

### Hardware measurements

The Pi 4 and X12 ran the updated app_server. Both passed the light UI
palette, longer and shorter title shadow (zero incorrect pixels), 120
concurrent direct captures, idle writes under an overlay and five
resizes, including 12288×256 and 256×12288. The Pi passed the V3D
private buffer checks and 40 translucent moves at 25.68 ms p95.
The X12 recorded 59 GPU slide frames across both motion tests, including
interruptions. Its 724 GPU and 468 CPU compositions included 457 CPU
frames attributed to size or rectangle limits. There were 16 discarded
presentations. No direct presentation failed.

Each timing is p95 milliseconds across 64 events. CPU figures are
percentages of one core over the three-second idle sample. The first
CPU column covers all app_server threads, the second the compositor
thread alone. The peer is an 800×600 logical static direct window.

| Desktop | Peer | Cell | Scroll | Move | Server CPU | Compositor CPU |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Pi 4, 3840×2160, 200%, Summit | No | 24.09 | 25.04 | 20.14 | 37.50% | 0.22% |
| Pi 4 with Summit | Yes | 21.60 | 25.91 | 21.85 | 43.59% | 4.25% |
| X12 Iris Xe, 1920×1280, 150% | No | 17.10 | 16.92 | 17.23 | 0.62% | 0.01% |
| X12 Iris Xe | Yes | 18.21 | 18.78 | 17.33 | 1.99% | 1.42% |

Summit ran with `SUMMIT_DIRECT_PRESENT=0`. With Summit and a peer,
scroll p95 had previously reached 33.96 ms. The following three-run
series repeated the same 64-event scroll test on each revision. Compared
megabytes cover all the mirror scans during the three runs, including
the cell and move workloads.

| Pi 4 change | Scroll p95 (ms) | Compared MB |
| --- | --- | ---: |
| Alternate after two quiet seconds | 28.92, 28.41, 28.92 | 507 |
| Alternate sooner and let idle repaints yield | 34.13, 29.75, 30.29 | 492 |
| Also join a pending CPU flush and cancel interrupted slides | 25.23, 24.78, 23.00 | 480 |

Individual events still exceeded 33 ms in the full suite. Total server
CPU with Summit remained high. In a separate five-second sample during
development, the server's Summit application and browser window threads
together accounted for about 32% of a core. The idle test now reports
compositor and helper time separately.

At 4K the Pi used CPU fallback for most slide frames. The full-window
motion suite with Summit produced one GPU slide composition. It missed
simultaneous Show All motion on one axis and sampled a partially painted
vertical return at 750 ms. A separate vertical return reached the correct
endpoint at 691 ms without a sample containing both workspaces. Four
switches with ordinary desktop content produced one GPU slide composition
and one discarded presentation. Those counters cannot establish whether
that GPU frame reached the panel. Smooth 4K motion remains open.

At 1920×1080 and 100% scale the motion tests produced 12 GPU slide frames,
and both axes, interruption and Show All passed. The 4K palette and all
five resizes passed again after returning to 200%. The repeat at 4K
passed all five motion checks, including both axes, interruptions and
Show All. Scroll p95 without the peer measured 25.26 ms on that run.

Intel and NVIDIA each matched 10,087,704 reference pixels. Both passed
separate tests for sparse resize uploads, stale revisions, device loss
and allocation failure. On NVK the headless GTX 1070 passed
13 checks against the installed server with a matching Game Kit scoped
to the test process. Its buffered scroll p95 was 13.76 ms or 13.72 ms
with a peer. The final Vulkan upload code ran in the standalone test.
There was no new AMD hardware run. See the [ROCK 5 ITX test
record](../rock5-itx/STATUS.md#buffered-gles-compositor-checks-on-25-december-2026)
for Mali readback and live client capture.

The x86_64 QEMU CPU run passed palette, capture, clipping, resizing,
statistics and both motion tests. ARM64 QEMU passed the same static
checks and reached both workspace endpoints, but missed intermediate
samples during both motion tests, including Show All. Display mapping
was unavailable in both guests.

### Follow-up on 25 December 2026

The 32% Summit sample was reproducible in the first five seconds after
four workspace changes. With 150 tabs the server spent 14.70% of a core
in the application thread and 17.50% in the window thread. The next
five seconds measured 5.34% and 6.36%. The work drained away at idle.
Each tab's WebKit visibility filter queried the workspace for the window
message and for its 286 copies to views. This produced 43,050 visibility
queries per switch. Counting only the window delivery reduced that to
150. In a private library test of that change on the Pi, both threads
used less than 0.05% of a core after the switches. Summit commit
79bc22c8 applies the change in WebKit. A 48-view test of the actual
filter on the Pi and X12 counted 2,400 calls before and 48 after, with
all child notifications preserved.
Summit's `tools/test-engine-workspace-visibility.py` builds the filter
from the pinned engine patch. Both versions reproduced those counts
on the Pi 4, X12, Rock 5 and both QEMU architectures. Move, resize,
minimize and restore still produced one check per tab.

A second test used a separate profile on the Pi and checked that Summit
had opened all 150 tabs. The figures below combine the two app_server
threads for that instance only. Each column is a five-second sample,
as a percentage of one core. All three samples before the switches
read zero. The private library counted workspace queries with and
without the duplicate checks. The installed WebKit was unchanged.

| After four switches | 0–5 s | 5–10 s | 10–15 s |
| --- | ---: | ---: | ---: |
| Installed Summit | 17.00 | 24.75 | 0.00 |
| With query counters | 16.75 | 24.59 | 0.00 |
| With counters and one check per tab | 0.00 | 0.00 | 0.00 |

After the Pi reboot, the physical connector reported no monitor. For
the 4K runs a separate app_server used the Pi's V3D and Mesa copy path
with a 3840×2160 memory target, 200% scale and simulated 60 Hz retrace.
The live image and both captures agreed on the light UI color d8d8d8.
Three pairs of busy horizontal and vertical tests showed 12 complete
slides with two GPU compositions each and zero CPU slide frames. The
first intermediate copy completed 198–243 ms after the switch request
and the second at 281–326 ms. All interruptions and paired restores
passed. Overview used five GPU frames and backdrop blur used one.
The results show intermediate motion on V3D. The slides are still well
below 60 Hz and these timings exclude physical HDMI scanout.

Both GLES renderer tests kept a real private fence across an injected
timeout, invalidated it on simulated loss and verified replacement pixels.
In the private 4K server four separate simulated resets after known fence
completion each triggered CPU fallback and one successful restart of
GLES in the same server. Each time the stream reached its endpoint and
the display palette passed.

### Display, pacing and recovery checks on 25 December 2026

The desktop regression script has three additional opt-in groups. Use
the platform name `pi`, `rock` or `vulkan` with a mapped, unobscured display.

* `chrome` compares stable pixels on the real Deskbar, a decorated
  window's title tab and its panel against a device-resolution capture.
  It reads scanout first and again after capture, since the clock can
  change. At least 90% of each area must remain stable. The stock test
  also requires exact menu, tab and panel palette values. For a custom
  theme run `compositor_chrome_test` without `--stock`. Leave Deskbar
  visible and the pointer outside those areas.
* `dpms` powers the display off and on three times. A direct client
  changes its marker after each wake. A fresh display mapping must see
  the new color before capture. For an external scale or mode change
  run `compositor_display_change_test --display` and change the display
  within 30 seconds of the readiness message.
* `stream 18` checks the p95 gap between visible updates in milliseconds.
  Each workload must display at least 95% of the posted markers. Four
  passes of 60 events start at different phases of the refresh period.
  The workloads cover cell edits, scrolling, moving and resizing, first
  alone and then beside an idle 800×600 direct window. The test also
  reports event-to-marker latency, worst gap and posting delay.

The display flush thread can already pace ordinary buffered damage at
retrace. Waiting again in the compositor delayed some updates by another
refresh. Animations and active direct writers keep their pacing. On a
direct backend, CPU repair and direct presentation can alternate during
a resize, so those frames still share one cadence.

Three runs at 60 Hz gave the following results. Times are the largest
individual p95 in ms over the 24 workloads. The two timing columns
measure different intervals. These samples do not guarantee every
frame met its deadline.

| Desktop | Visible markers | Gap | Event to marker |
| --- | ---: | ---: | ---: |
| Rock 5 ITX, 1920×1080, Mali GLES | 5,758/5,760 | 16.86 | 20.71 |
| X12, 1920×1280 at 150%, i915 Vulkan | 5,691/5,760 | 16.93 | 33.16 |
| Isolated Pi 4, 3840×2160 at 200%, V3D | 5,756/5,760 | 17.22 | 33.11 |

The Pi run used a memory framebuffer with simulated retrace. On the
GTX 1070 an isolated 1080p NVK compositor showed 1,920/1,920 markers in
one run, with a maximum p95 gap of 16.89 ms. The installed older server
showed 1,910/1,920 and missed the 18 ms budget on resize beside the
direct client (24.29 ms). The workstation was left running that server.

All four live displays matched their stable Deskbar, title and panel
pixels. The Pi was at 640×480 with HDMI disconnected. The X12 and
GTX 1070 passed three DPMS cycles each. The X12 passed a 150% to 125%
scale change and returned to 150%. A three-second suspend to idle
resumed i915 with the palette intact and Vulkan active.

Both Iris Xe and NVK matched all 10,087,704 reference pixels. The test
also exercised RADV import and generation changes with substitute memory
on those Vulkan devices. No physical AMD test was performed in this run.
In separate isolated servers, two simulated fence timeouts and two
device losses per GPU each led to CPU fallback, recovery and successful
GPU transitions and palette checks without restarting the server.
Fault injection followed known completion of the real GPU work.

The capture-only transition test samples along the direction of travel
and watches both Show All windows in one band. It checks the whole
desktop at the endpoints. The x86_64 KVM guest passed both axes. On
an overloaded build host an ARM TCG frame took 1,002 ms and the guest
missed motion and endpoints. The same checks passed with QEMU instruction
counting at shift 2. That run tests correctness, not real-time pacing.

### Screen sharing and paced readback on 25 December 2026

Run the `observer` group on a mapped desktop with the compositor enabled.
The test registers a screen observer, checks the initial copy and reads
the changed area after switching workspaces in both directions. It also
checks the displayed colors and per-effect GPU activity. It releases the
observer before the interruption and Show All tests.

On V3D an observer, a software cursor or an unavailable output can
prevent direct presentation. With BGRA readback support the compositor
can still render on GLES and read the damaged rectangles into the
desktop drawing buffer. The regular flush then presents them. Direct
presentation is reconsidered on the next frame. A temporary conflict
with an idle direct client's queued copy still uses the CPU shortcut.

With a screen observer on an isolated 3840×2160 Pi desktop, each slide
went from three CPU frames and zero GPU frames to two GPU frames and
zero CPU frames. Minimize and restore also ran on GLES. A separate
busy-window run covered both axes, with 16 GPU slide frames and zero
CPU slide frames. The 60 Hz stream test saw 5,755/5,760 markers across
three runs. These used V3D, a memory framebuffer and simulated retrace.
The live Pi, X12 and Rock 5 desktops all passed the observer group.

Both physical HDMI ports were disconnected during the live Pi retest.
The 1280×480 fallback desktop used buffered V3D. Pacing its ordinary
updates at the display flush reduced the highest per-workload p95
latency from 33.89 to 21.48 ms. The highest p95 gap fell from 33.13
to 17.38 ms. Visible markers went from 2,850 to 2,858 out of 2,880,
without a second direct window. The blur counter now records only
frames that actually have a visible active filter. Eight edits outside
the glass went from 19 reported CPU blurs to zero. Eight edits inside
resulted in eight GPU blurs and zero CPU blurs.

### Retrace with a drawing interval on 25 December 2026

Run `retrace_test blanks 10 --delay-us 12000` on a 60 Hz display to
spend 12 ms per frame outside the retrace wait. The KMS accelerant
checked for waiters just after waking all of them. Even a client
drawing every frame could appear idle once a second. Both the main
and output clocks now sample the queue before releasing the waiters.
The one-second grace period for idle clocks is unchanged.

The X12 eDP panel runs at 59.86 Hz. For delays of 12,000, 3,300 and
10,900 µs, the counts in ten seconds went from 590, 599 and 589 to
599 each. The longest intervals went from 33.47, 17.10 and 33.49 ms
to 16.93, 17.19 and 17.04 ms respectively. The X12 passed three
display power cycles, a scale change and a three-second suspend to
idle with i915 and Vulkan active on resume. The desktop stream still
missed markers in short CPU repaints, even with this clock fix.

### Small copies, solid tiles and late restores on 25 December 2026

The X12 had a second source of missed frames. Short CPU copies could
finish before the scan, without ever updating the hardware timestamp.
Once a second the flush switched back to waiting on a semaphore. The
observed gaps of about 36 ms coincided with this switch. The flush now
asks for a fresh hardware timestamp when its sample expires. A start
time reported during blanking can refer to the upcoming scan.

With the retrace clock fix alone the X12 showed 5,686/5,760 markers.
Renewing the timing sample raised that to 5,725/5,760. The highest
per-workload p95 gap was 16.93 ms. In an eight-phase run the largest
gap without a peer fell from 66.63 to 33.52 ms. All 480 scrolls and
480 resizes in that run were visible. The desktop passed 30 checks,
three display power cycles, a scale change and suspend to idle.

The GTX 1070 workstation had no active physical output. The NVIDIA
display query reported all eight display targets disconnected and
`retrace_test` reported no retrace support in that state. Its live
power-cycle and pixel checks cover the headless framebuffer only.

On GLES, a solid check now covers smaller rectangles inside the same
tile until the revision changes. Revision zero always requires a new
check. A display generation change discards the history. The Pi and
Rock 5 renderer tests verified edits inside and at the last pixel,
smaller and larger crops, untracked content and generation changes.

A Pi 4 benchmark compared all pixels in 360 frames at 3840×2160 across
three scenes and four implementations. All matched. With reuse alone,
the median time for the last of three slide positions fell from 46.2
to 40.1 ms for a mixed scene and from 46.6 to 35.2 ms for a flat scene.
For a gradient the times were 50.4 and 50.5 ms. These totals include
the GPU wait and the copy to the memory framebuffer.

During one 4K observer run a restore jumped from the fade at 67 ms to
157 ms of a 180 ms animation. It reached the endpoint with no sampled
intermediate size. The compositor now limits the step from the fade
to a third of the duration. The initial jump from the anchor and the
cutoff after a stall are unchanged. Replaying elapsed times of 0, 67,
183 and 300 ms in an isolated server moved the third frame to 127 ms.
The same observer test saw one and two intermediate samples in the two
old-timing replays and six each in the two new ones. These counts vary
with sampling phase. The live server and test client have no clock
override. With natural timing all eight subsequent observer runs
passed. Sixteen switches showed two GPU compositions apiece and no
CPU slide frames. The test still requires the endpoint by 750 ms.

### Restoring a window during its first paint, 25 December 2026

The decorator can mark a restored window's buffer ready before the
client finishes painting. At 4K the compositor sometimes tried to
upload it while its painter held the lock, even though the first zoom
step was completely transparent. The compositor now skips transparent
sources and counts a scale only when drawing a snapshot or a live
scaled layer. It gives a new restore up to 90 ms for the first paint.
A group already moving keeps its own clocks. While the restore is
invisible, the GLES worker can defer up to five ticks within that
budget. It releases the display lock and carries all damage forward.
Synchronous captures still draw immediately.

The isolated Pi server used V3D at 3840×2160 and 200% scale with a
screen observer and simulated retrace. In eight runs with transparent
uploads removed, the first visible composite finished in a median of
265 ms after the first restore preparation. Deferring empty redraws
and allowing the painter to finish lowered that to 143.5 ms. The
number of visible scaling frames rose from 12 to 24 across eight
restores. All 24 were GPU frames. The 16 workspace switches used 32
GPU frames and no CPU frames. In separate busy tests both axes passed
minimize, restore, interruption and paired Show All. The live Rock 5
also passed all of these, with ten GPU frames for each restore.

### GLES tile loads on the Pi, 25 December 2026

The incoming and outgoing strips together cover the desktop. Starting
the slide with a full clear lets V3D skip loading the previous image.
The clear resets the scissor to the target bounds. Other draws retain
their existing pixels. A Pi 4 benchmark compared the previous path,
invalidation and a clear, in both orders. All pixels matched across
270 frames at 3840×2160. Invalidation left GPU wait times essentially
unchanged. The clear saved about 5 ms per frame.

Median total times in ms for the last of three slide positions include
the GPU wait and the copy to a memory framebuffer.

| Scene | Previous | Invalidate | Clear |
| --- | ---: | ---: | ---: |
| Gradient | 49.3 | 48.0 | 42.6 |
| Flat and textured | 39.8 | 39.8 | 34.7 |
| Flat | 35.0 | 35.1 | 30.2 |

The isolated 4K desktop passed both busy slide axes, screen observation,
palette, blur and Overview. Three motion runs displayed 5,753 of 5,760
markers. The largest p95 gap was 17.38 ms. These are small updates.
Full-screen slides remain slower than one refresh. Both the Pi and Rock
5 passed the standalone test of all four slide directions, including
zero-byte repeat uploads.

### Captures across a display flip, 25 December 2026

Two successive view paints can land in different display shadows. The
first copy used to acknowledge the latest queued request, including
one still waiting in the other shadow. This could return an old pixel
from a synchronous capture or leave the old color on screen after the
capture returned. Each output now tracks the oldest request in each
shadow and acknowledges only the contiguous sequence that has reached
the display. If another update was already waiting at a single-output
flip, the next flip starts 0.5 ms earlier. The copy still waits for
vertical blank.

For each of 144 pairs on each machine the test varied the gap from
9 to 16.4 ms, synchronized the second paint and immediately requested
a small screenshot. It compared both the capture and the mapped
display with the second color.

| Desktop | Old stale captures | Old stale display samples | New stale captures / display samples |
| --- | ---: | ---: | ---: |
| Pi 4 | 52 | 52 | 0 / 0 |
| Rock 5 ITX | 76 | 76 | 0 / 0 |
| X12 | 0 | 67 | 0 / 0 |

The X12 can now combine consecutive small view edits in the display
flush, including when a quiet direct window is elsewhere on screen.
The check uses the visible layers in the damaged region. A Deskbar
repaint over an obscured part of a direct window need not read that
client. Changed direct buffers, active effects and mixed presentation
still need pacing.

With an idle direct peer, eight one-second runs per workload on the
X12 reduced p95 latency for cell edits from 32.10 to 16.12 ms,
scroll redraws from 29.96 to 20.38 ms and moves from 32.49 to 20.40 ms.
All three showed 480 of 480 markers. Resizes crossed the CPU/GPU
threshold and stayed near 33 ms, with 474 of 480 markers compared
with 478 previously. In 32 runs per workload with the peer, scroll
showed 1,918 of 1,920 markers and resize showed 1,898.

### Larger windows and retained pixels on 25 December 2026

Run `tools/airos/compositor-regression.sh pi large 18` on a mapped
desktop with at least 908×664 logical pixels. Use `rock` for Mali
and `vulkan` for the Vulkan backends. This runs
`compositor_latency_test --stream --large` with an 800×600 window,
including a 60-pixel move and resize. It checks the same four workloads
and the same 95% visibility threshold as `stream`, without a second
window. The 18 ms limit applies to the p95 interval between visible
markers. A small interval can coexist with appreciable input latency.
Use `--capture --large` for untimed correctness checks on QEMU.

In an isolated 3840×2160 desktop on the Pi 4, clearing even a two-pixel
exposed strip could load the previous frame into V3D. A solid draw
reduced the median total for a 1602×1200 update from 17.13 to 9.69 ms.
Discarding the previous target contents before rebuilding and publishing
only the damaged pixels brought it to 8.17 ms. The same three runs at
2304×1408 took 20.19, 14.83 and 12.20 ms. The totals include the copy
to a memory framebuffer. Slides retain their full-screen clear.

Direct V3D can now handle ordinary updates up to 2560×1440 device pixels.
Above 1920×1080 it also bounds the combined area of the source crops.
For large repaint requests it checks up to 64 full-width bands. Skipping
an upload requires an exact match of the old and new solid color,
including alpha. Skipping the corresponding draw and display copy also
requires a consecutive paint in the same opaque window, the same
location, texture history and output generation, and a successful
preceding direct presentation. The region must match or be inside a
single rectangle from that presentation. A scene repair, capture or
direct writer cannot use this shortcut.

During resize, changes to window geometry now preserve a rectangle of
opaque content at the same origin in the same backing store. Other damage
still applies inside the rectangle. This often leaves only small CPU
copies of exposed strips and moved controls. The resize test moves a
child view, changes another in place, and checks the window underneath
after growing and shrinking along both axes. Both the CPU and buffer
measurements use the server that owns the test windows. On the isolated
Pi desktop at 200%, the wide and tall cases each added 11,534,336 bytes.

A fresh minimize or restore repairs the window and its shadow, plus
pending damage. Interrupting another effect retains full-screen repair.
The minimize snapshot can reuse a texture with a matching identity
and revision. In six Pi 4 runs the first minimize frame uploaded zero
bytes each time, down from 8,216,640. The median time to the first
presentation fell from 79 to 46 ms. These measurements used simulated
60 Hz retrace with the Pi's native V3D renderer.

The following Pi measurements used eight one-second runs at different
phases of the refresh period, with the same moving markers as the
standard test. Sizes are logical pixels at 200% scale. Each entry counts
visible markers out of 480, before and after the larger-window changes.

| Size | Move | Scroll redraw | Resize |
| --- | ---: | ---: | ---: |
| 800×600 | 248 → 480 | 238 → 480 | 361 → 478 |
| 1152×704 | 248 → 480 | 174 → 479 | 240 → 477 |

For the second size, the final p95 gaps were 17.83, 16.87 and 16.80 ms.
The old scroll run had a 992 ms outlier. A separate repeat experiment
found that a busy painter could force a whole-window display copy on
each retry, even when only the top of the window had changed. The
compositor now carries the source across a retry of the only layer
when no window has been read yet. It waits outside desktop locks for
up to four short delays totalling 3.75 ms. Eight more runs displayed
3,830 of 3,840 scroll markers. The largest p95 gap was 16.86 ms.

Two test windows, one decorated and the other borderless, were each
tested separately at both sizes. Across 48 repaints per case, the
display matched all 501,999,744 pixels checked during partial occlusion,
exposure, movement and resize. The test also checked small screenshots.
The display was the memory target above. The physical Pi connector
still reported no monitor.

On the same Pi target, six pairs of busy horizontal and vertical tests
showed intermediate motion on all 24 completed workspace switches.
Each used two GPU slide frames and zero CPU slide frames. All 12
interruption checks passed. The measured minimize, restore and Show All
operations used 36, 34 and 36 GPU frames respectively, with no CPU
frames in those operations. In the 20 switches with complete timing
traces the first presentation finished 212–252 ms after the request,
and the second 279–335 ms after it. These full-screen animations still
take several refresh periods per frame.

On the X12, the regular 800×600 test passed at 150% scale with 959 of
960 markers and a maximum p95 gap of 16.89 ms. Three runs with the
smaller window, alone and beside an idle direct client, showed 5,754
of 5,760 markers. The highest p95 event-to-marker latency fell from
30.18 to 20.40 ms after limiting resize damage. The desktop passed 30
checks, three display sleep cycles, a scale change, suspend to idle
and the new resize cases. The Rock 5 passed the same large-window
timing budget at 100% scale.

The GTX 1070 ran the new Vulkan compositor on an isolated 1920×1080
framebuffer, with no physical output. Three regular stream runs showed
5,760 of 5,760 markers. The large test showed 960 of 960 with a maximum
p95 gap of 16.90 ms. Both busy slide directions, effects, capture,
palette, and the new resize cases passed. No new AMD desktop was tested.
Both x86_64 and ARM64 QEMU passed the resize and transition tests.
The ARM64 run used instruction counting at shift 2.

### Preparing the first frame on 25 December 2026

The first large V3D upload now records the colors of solid horizontal
bands. A scroll that repaints a smaller rectangle inside that first
paint can reuse them. In one 2304×1408 device-pixel example, the first
scroll uploaded 2,064,384 bytes, down from 12,976,128. Across eight
runs the median delay to the first marker fell from 47.2 to 28.7 ms.
The number of displayed markers rose from 3,830 to 3,838 of 3,840.
The largest p95 display interval rose from 16.86 to 17.28 ms.

On direct V3D displays larger than 1920×1080 the first version prepared
tiles of the old desktop during the first wait for the focused window.
It checked the 16.67 ms budget between tiles. Drawing still checks the
actual crop, snapshot revision and display generation. If an incoming
window was busy, this build dropped the locks and retried the same
position up to four times, with 3.75 ms of scheduled delay in total.
It could still draw on the CPU after the last attempt. A synchronous
capture never waits for these retries.

The Pi 4 ran V3D on a 3840×2160 memory framebuffer at 200% scale with
simulated retrace. Timing here ends when each presentation completes.
With busy windows the median time from the switch request to the first
presentation fell from 231 ms over 24 switches to 216.5 ms over 32.
The second fell from 311 to 299 ms. Both slide directions and all 16
interruptions passed. The 32 switches produced 64 GPU slide frames and
no CPU slide frames. Minimize, restore and Show All produced 48, 47 and
48 GPU frames respectively, also with no CPU frames. Without the extra
background windows the median first presentation took 185.5 ms versus
183 ms before, and the second remained at 249.5 ms. These tests still
show only a few full-screen frames per switch.

Four forced lock misses at each position produced 32 retries followed
by eight GPU frames. With six forced misses the compositor reached the
retry limit and drew 12 CPU frames. Both runs passed the motion and
interruption checks. A separate test injected four context losses
before the first tile upload. The same process recovered four times
and returned to GPU slides after drawing on the CPU.

The 300 ms test passed on both axes with busy windows and with screen
observation. The first mixed samples took 195–233 ms and 228–252 ms
respectively. A deliberate 1 ms limit failed in both directions. The
regular streams showed 5,759 of 5,760 markers, and the 800×600 stream
showed 959 of 960. The largest p95 interval was 17.41 ms. All four
large-window exposure tests passed across 501,999,744 display pixels.

### Vulkan cache rollover on 25 December 2026

The old size check allowed the current scene to fit but overlooked
space still occupied by other workspaces. The renderer could run out
of packed source memory after recording part of a frame. It now checks
how many new pixels and cache entries the scene needs before recording
any commands. This accounts for retained resize padding, shared buffers,
snap previews, scaled windows, workspace snapshots and Overview. Direct
polling keeps its comparison baseline. The renderer test replaces one
of two large textures, verifies the resulting pixels, checks zero
repeat uploads and separately fills all 512 source entries.

On isolated 1920×1080 targets, seven pairs of switches per GPU exposed
six Intel and eight Nvidia slide fallbacks in the traces before this
change. Repeating the same sequence produced 164 Intel and 170 Nvidia
GPU slide frames, zero CPU slide frames and zero cache failures. Both
devices passed the new cache test and the 10,087,704-pixel comparison.
The same server process on each GPU recovered from two simulated late
fences and two simulated losses after actual completion. Each recovery
passed motion and palette checks. No physical display was attached to
the GTX 1070.

The table gives the first mixed sample range for four busy switches
and two with a screen observer, followed by the total GPU slide frames.
Every row passed the 300 ms test with zero CPU slide frames.

| Desktop | First mixed sample | GPU slide frames |
| --- | ---: | ---: |
| Pi 4, 640×480, buffered V3D | 50–107 ms | 72 |
| Rock 5, 1920×1080, Mali | 35–75 ms | 68 |
| X12, 1920×1280 at 150%, Iris Xe | 49–90 ms | 68 |
| Isolated GTX 1070, 1920×1080, NVK | 48–73 ms | 74 |

Sixteen further switches on the live X12 produced 186 GPU and zero
CPU slide frames. The X12 passed all 30 desktop checks, three display
sleep cycles, a scale change to 125% and back, a three-second suspend
to idle and 144 immediate capture and display pairs. At 60 Hz, the
X12 showed 5,759 of 5,760 regular markers and 959 of 960 large-window
markers. The GTX 1070 showed all 5,760 and all 960. The largest p95
intervals were 16.89 and 16.90 ms respectively.

Both physical HDMI ports on the Pi 4 still reported disconnected.
On its fallback framebuffer all 33,686 stable Deskbar, title and
panel pixels matched. The 144 capture and display pairs passed,
as did two runs of 48 pairs and 120 concurrent captures each.
The live stream showed 957 of 960 markers with a maximum p95 interval
of 16.89 ms. Both architectures passed the QEMU smoke tests.

### Reusing a snapshot on the Pi 4, 25 December 2026

The 3840×2160 V3D test above used a separate desktop at 200% scale
with simulated retrace. The same 33,177,600-byte allocation survived a
minimize, both directions of a slide and Show All. After 5.4 idle
seconds the count of desktop-sized buffers returned from four to three.
In the busy scene the median time to finish the outgoing snapshot
fell from 37 ms in 12 switches to 21 ms in 16 switches.

The compositor also tried preparing outgoing tiles on the second wait,
with its own 16.67 ms budget. That shortened the first two steps, but
11 of 12 busy switches then drew one more intermediate frame for just
5–22 pixels of remaining travel. The median time from request to
composing the destination rose from 295.5 to 351 ms. Skipping this
last step near the end of the easing curve brought it back to 294 ms.

| Scene | Switches | First presentation | Second presentation | GPU slide frames | CPU slide frames |
| --- | ---: | ---: | ---: | ---: | ---: |
| Two extra backgrounds | 20 | 197 ms | 274 ms | 40 | 0 |
| Ordinary windows | 12 | 146 ms | 201.5 ms | 35 | 0 |

The times are medians from the switch request to the end of each copy.
With a screen observer, all eight additional switches showed motion
and used 16 GPU slide frames, zero CPU. The observer test saw its
first mixed sample at 201–230 ms. The busy tests also used 37, 30 and
30 GPU frames for minimize, restore and Show All, with zero CPU frames.

The normal Deskbar ran on the separate desktop with a different
application signature and its own settings. After horizontal and
vertical switches and a switch with screen observation, the stock
palette check matched 82,080 Deskbar pixels, 15,000 title tab pixels
and 38,544 panel pixels on each pass. The physical HDMI ports remained
disconnected during these tests.

The two large windows displayed 2,874 of 2,880 movement, scrolling
and resizing markers. The highest p95 gap was 17.70 ms. All four
partial exposure tests passed across 501,999,744 pixels. With the same
slide timing the six busy and observed switches on the X12, Rock 5
and isolated GTX 1070 used 66, 66 and 71 GPU frames respectively,
with zero CPU slide frames. The X12 passed three display sleep cycles,
a scale change and suspend to idle.

On the live Pi at 1280×480 with Summit running and both ports
disconnected, 28 switches produced 319 GPU and four CPU slide frames.
One CPU frame appeared in a mixed run of 12 switches and three more
in 16 with a screen observer. The server recorded one busy buffer
and no synchronous capture in each affected interval.

The V3D slide retry limit now includes delays of 4 and 8 ms if the
first four attempts to reacquire the buffers fail. In the isolated
4K test, six forced misses per position produced 48 retries followed
by eight GPU frames and zero CPU slide frames. The same injection
had previously exhausted the retry limit. Seven forced misses per
position now produced 60 retries followed by ten CPU slide frames.
Both tests passed horizontal, vertical and interrupted switches.

After restarting the live Pi at the same 1280×480 with Summit open,
the 12 mixed and 16 observed switches used 139 and 183 GPU frames
respectively, with zero CPU slide frames. The first mixed samples
took 42.3–108.0 ms. All 33,686 stable Deskbar, title and panel
pixels matched and the stock palette checks passed. The change is
specific to workspace slides. The 14 minimize operations still used
three CPU frames alongside 150 GPU frames. Restore and Show All
each used 140 GPU and zero CPU frames. Both QEMU architectures passed
the horizontal, vertical, resize and effects checks.

## Verification and next steps

From a configured build directory, run `jam app_server amdgpu_kms.accelerant Appearance FlatDecorator
Terminal vulkan_compositor_test vulkan_scanout_test pi_compositor_test gles_buffered_test
compositor_palette_test compositor_chrome_test compositor_bitmap_copy_test
delayed_message_test device_copy_retry_test compositor_direct_clip_test
compositor_display_change_test compositor_backend_test compositor_tab_shadow_test
compositor_transition_test compositor_resize_test compositor_flicker_test
compositor_latency_test
compositor_window_effects_test compositor_effects_test
compositor_scene_test compositor_scene_view_test`.
On x86_64 with Mesa also build `Terminal-OpenGL`. Run `vulkan_compositor_test` on the target, then
`vulkan_compositor_test --bench`. Exit 77 means no eligible device.
Use `--software` to permit a software ICD for correctness testing. Both shaders
are checked in as SPIR-V in `Blend.inc` and `BitmapCopy.inc`. Regenerate them
with `src/servers/app/compositor/compile.sh` after editing either .comp file.
On hardware with shared imports run `vulkan_compositor_test --bitmap`, then
`compositor_bitmap_copy_test` on an unobscured workspace. Verify the
`Vulkan bitmap copy` log on a sufficiently large display. A passing color
check alone also covers CPU fallback.

On a composited desktop run `compositor_direct_clip_test` with its window
unobscured. It first checks both constructors with `B_NO_DIRECT_CONNECTION`,
checking for callbacks, changed pixels and untouched pixels. With
`--display` it also checks 48 pairs of paints against both a capture
and the mapped display, without a settling delay after the second
paint. It then
resizes a direct window while issuing normal view drawing
commands and capturing the screen on another thread. It then writes a
sample directly into the buffer and checks that it appears without a view
invalidation. It checks a second write whose raw RGB matches the previous
filtered output, then removes the filter and checks the original RGB.
Repeat at 100% and 150% scaling.

Run `compositor_flicker_test` with focus animations enabled. Use
`--display` to sample the mapped display on supported hardware. The test
raises two overlapping windows in turn, then grows and shrinks the front
one. It repeats with a direct window. Only blue or yellow may appear at
the sample points, even while the view takes 8 ms to paint over its
magenta background. Without `--display`, each capture also exercises
synchronous composition.

On resize, the compositor gives the window thread and client up to
about one 60 Hz refresh to finish the border and view update. It releases
the desktop locks between attempts. Further resizes during the same
outstanding update leave the original deadline in place.

Run `compositor_resize_test` on an otherwise idle composited desktop. It
compares app_server window buffer area sizes before and after swapping
the axes of a wide window, then checks the color after larger resizes.
Keep the upper left of the test window unobscured. The byte counts are
changes in reserved area size across the server, excluding the initial
256×256 window. They do not measure resident RAM.

In x86_64 QEMU at 100% scale, changing 3072×256 to 256×3072 increased the
original buffer from 3 to 36 MiB. The revised server kept both at 3 MiB.
The old server also missed the 256×12288 frame for three seconds in one
run. A separate QEMU build forced the latter allocation to fail for
950 ms. The timer retried at 105, 605 and 2105 ms. The third pass restored
the window without further input. The fault injection was local to that
test build. In the final build the resize, direct clip and transition tests
passed at both 100% and 150% scale with the CPU compositor.

The Vulkan correctness test compares the blur to the CPU fallback, including
partial tiles, row padding, a sharp foreground and a 1920×1280 frame.
It also checks a cropped blur against the full filter inside the sample
margin and exercises sparse edits at cache-line boundaries.
`vulkan_compositor_test --blur-bench` alternates a cached draw with and
without blur. It reports median offscreen times after warmup and excludes
display presentation. It also measures staging a narrow edit.

Run `compositor_transition_test` on an unobscured composited desktop with
two or more workspaces of the same resolution and scale. It creates test
windows on two workspaces, samples the screen while minimizing, restoring
and switching, then interrupts a switch and checks the original workspace.
It then sends Deskbar's Hide All and Show All requests to two windows and
checks that both are hidden, expand together and regain their original size.
The test temporarily changes workspace and focus. On desktops exceeding
the compositor snapshot budget, it limits the test window to 3200 × 1800
device pixels and reports endpoint-only checks for workspace switches.
Window animations still require intermediate frames.

Use `vulkan_compositor_test --wide` on devices with room for two
11519×2160 sources and a full-size output. It checks both sides of
a vertical seam in an offscreen frame. The Framework passed this test
at its full virtual resolution. This checks cache capacity independently
of the 32 MiB snapshot limit on workspace slides.

Run `vulkan_scanout_test` only on an uncomposited NVK, RADV or i915 display.
It needs a visible 800×600 logical direct window with a mapped drawing
buffer. The optional arguments are logical left and top, defaulting to
100 and 100. The system test for the complete compositor is to boot the prototype
with GPU acceleration selected, move a large window and confirm direct display in
Appearance. Check screen capture and cursor changes, then retest after a
mode switch.

* x86_64 and arm64 built the server, preferences, decorator, Terminal and
  test. The Terminal GL add-on built on x86_64 and its fragment shader
  compiled with glslang. The arm64 build lacked Mesa.
* The Iris Xe, GTX 1070 and Linux llvmpipe each matched all 10,087,704 reference
  pixels across 24 frames. The test also checks a discarded upload, direct
  refresh, clipping, nonzero readback offsets, invalid sizes, padded output
  pitch, guard pixels, repeated presentation and stale mapping identities.
* The extended scaling and upload tests passed on llvmpipe and Iris Xe.
  They cover enlargement, reduction, guard pixels, bounds and changing
  one row. The 24-frame reference run uploaded 1,684,536 bytes on both,
  down from 3,362,568 bytes with whole-surface uploads.
* QEMU x86_64 exercised the original desktop and CPU fallback with Vulkan
  requested. The test covered drag and release, repeated offscreen moves,
  shadows, Terminal's 75% background, Defaults and Revert. At 100% and
  150%, airShot captured 1280×800 device pixels with and without the
  pointer. Region selection opened the expected crop in the editor.
  At 150% the tab and frame both had a two-pixel outer edge at each
  horizontal rounding position. Overview tests at 100% and 150% included
  keyboard activation, Escape, focused-app filtering, workspace switching
  and moving a window by dragging its preview. A running Terminal updated
  its preview while the other preview stayed unchanged.
* In QEMU at both scales the median measured window opacity during
  a drag was 84.8%. Dragging across another card and back to the same
  point reproduced the same frame. Canceling restored the original grid
  pixel for pixel. The overlapping thumbnail test passed on llvmpipe and
  Iris Xe, including reuse of the window surface without another upload.
* The physical X12 delivered Left Option and A with identical timestamps.
  QEMU at 100% and 150% toggled Overview using the X12 USB ID and the
  folio keyboard descriptor. The same report with another product ID left
  Overview closed. Check the updated USB driver on the physical folio.
* To exercise the X12 shortcut, use the folio keyboard descriptor on USB
  interface 0. Send an eight-byte report beginning with `08 00 04` (pad
  with zeroes), repeat it, then release with eight zeroes. Overview should
  open once. Repeat to close. Test both split releases by sending either
  `08 00 00` or `00 00 04` before the zero report. Check that typing
  Option then A in Terminal still enters á with the US keymap. In Overview
  move the selected window with Shift+2, then press 2 to visit it.
* The direct clipping stress test passed in QEMU at both scales, including
  the direct update after resizing. Click, keyboard activation and Escape
  returned windows from their preview positions. One 100% QEMU capture
  showed a split frame during the transition. Check pacing on direct
  Intel presentation and repeat with a busy direct window.
* QEMU at 100% and 150% passed the transition and direct clip tests.
  Both scales showed the two test windows expanding together on Show All.
  The Deskbar menu also restored two Terminal windows together at 100%.
  Intermediate screenshots sometimes showed a split frame on the emulated
  display. The final frames matched the expected workspace and window
  contents. Iris Xe and llvmpipe passed the offscreen test for translated
  strips and scaling with partial opacity. Verify live frame pacing on Intel.
* At 100% and 150% in QEMU the live switcher cycled applications in both
  directions and selected individual Terminal windows. At 150% Terminal
  output changed its card while the adjacent Appearance preview stayed
  pixel-identical. At 100% clicking a minimized card restored its window.
  Disabling previews, reverting the setting, and booting with compositing
  off selected the expected switcher.
* The switcher backdrop blurred in QEMU at both scales. Cycling changed
  only the cards. At 150%, two captures 2.4 seconds apart during Terminal
  output differed only inside its preview. Iris Xe and llvmpipe matched
  the CPU blur pixel for pixel. On the X12, 11 warmed 1920×1280 offscreen
  draws had a median of 0.84 ms for a cached image and 2.48 ms with blur.
  Verify live Intel presentation and input latency on the device.
* QEMU tested Show Desktop, snapping to halves and quarters, pulling
  tiles free and restoring focus. At 150% Shift hid the preview during
  a drag and releasing Shift brought it back. A quick corner drag placed
  Terminal alongside Deskbar. With both glass options enabled, menus,
  Overview and the live switcher returned to the expected desktop.
  Turning off switcher blur kept live previews sharp over a sharp desktop.
  Reopening Appearance preserved this choice and the glass options.
  With compositing off, the new controls were disabled, Ctrl+F11 left
  the windows in place, edge drags moved without tiling and Ctrl+Tab
  opened the classic switcher.
* With sparse uploads both llvmpipe and Iris Xe passed the 24 reference
  frames with 1,681,348 bytes uploaded. Check a blinking caret, scrolling
  and overlapping translucent windows on live Intel scanout for seams.
* Before enabling by default, run the complete desktop on hardware with the Vulkan
  driver, including Terminal GL, fractional scaling, multiple outputs,
  direct windows, screen capture, memory pressure and device loss. Check
  update synchronization during rapid resize and drawing, including recovery
  after sustained memory pressure and direct buffer allocation failures.
* Compare input-to-display latency and CPU use during drag, typing and scrolling
  before choosing a default.
