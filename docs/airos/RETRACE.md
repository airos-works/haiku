# Vertical blank (retrace) synchronization

Drawing that asks for `B_WAIT_FOR_RETRACE` reaches the screen at a vertical
blank, so video and animation do not tear. Since branch `retrace-sync`
(2026-10-12).

## What app_server does

app_server draws into a back buffer in memory and copies what changed to the
frame buffer the display scans out. A copy made while the scan passes through
it shows the top of one picture and the bottom of the next: a tear.

Since branch `vblank-flush` (2026-10-15) every copy to the screen is timed:

- Drawing, window moves and scrolling only mark what changed. The copies to
  the frame buffer are made by a *flush thread* once a frame, right after
  the display's vertical blank (`HWInterface::_FlushThread()`). The copy
  starts in the blank, goes from the top down in the order a `BRegion`
  keeps its rectangles, and runs faster than the scan, so the display never
  shows a half-copied picture. The thread holds the interface read locked
  while it copies, as a drawing window would.
- A large flush (over about 4 million pixels, a 4K display's half) is cut
  into bands of rows, one for the flush thread and one per worker thread (up
  to three, fewer with few processors): with N bands each has N times the
  scan's time for its rows, and all stay ahead of it while the whole copy
  takes less than a frame. On the X399 one core copies about 4 GB/s into
  the WX 5100's frame buffer, so a flush of its two 4K displays alone would
  take the whole frame.
- Each display output of a layout gets its own flush target (`FlushTarget`:
  the part of the frame buffer it shows, its own blanks, thread, pending
  region and workers), because the monitors scan at their own phases. The
  accelerant tells them apart with `B_GET_DISPLAY_OUTPUT_RETRACE_SEMAPHORE`
  (a semaphore per output; `amdgpu_kms` has it). Without it, one target for
  the whole frame buffer uses `B_ACCELERANT_RETRACE_SEMAPHORE`. Mirrors are
  left out: they show another output's part, which is timed to that one.
- A display that stops reporting blanks costs three 50 ms timeouts, then
  the copies are made unsynchronized for a second. An accelerant with no
  retrace semaphore at all gets the old behaviour: copies as drawn.
- The threads count copies that ended up behind the scan and report once
  a minute to the syslog. Where the accelerant tells where the scan is
  (`B_GET_DISPLAY_OUTPUT_SCAN_LINE`; `amdgpu_kms` computes it from the
  DRM vblank timestamp, which amdgpu takes from the scan position, and the
  mode's line time), each copy is checked against the hardware's scan
  line at its start and end; elsewhere the scan is estimated from the time
  since the blank over the output's rows, with the blank's own lines as
  the margin, and a frame's time is the one the display's timing gives
  (`period` in the report):
  `app_server: vertical blank flush DP-1: N flushes, N rects, N behind the
  scan (worst 0.00 frames, scan read from the hardware), longest 9.2 ms,
  period 16.666 ms, 4 bands`. A copy behind the scan at its start or its
  end is exactly what a capture of the display shows as a tear (the Cubie
  measurements below checked that criterion against its capture).
- `B_WAIT_FOR_RETRACE` drawing needs no wait of its own any more: it is
  copied at the next blank like everything else. It no longer paces the
  drawing program at the refresh rate (`retrace_test draw` reports hundreds
  of frames a second; the display shows sixty).

Before (branch `retrace-sync`, 2026-10-12), only drawing that asked for
`B_WAIT_FOR_RETRACE` was timed, in the drawing thread
(`HWInterface::WaitForRetraceBeforeCopy()`, still there for the unflushed
case); other drawing was copied at once.

Programs that write into the frame buffer themselves (`BDirectWindow`) wait
with `BScreen::WaitForRetrace()` before they write; airTime does since
`c6d8c0c` (its branch `retrace-sync`; `AIRTIME_NO_VSYNC` turns it off).

`BScreen::WaitForRetrace()` follows one output only (the driver's main
one). A program that copies into the screen itself, on any output, asks
`BScreen::GetScanTiming(frame, &timing)` instead (`<Screen.h>`, air/OS):
for the output that shows most of `frame` (screen coordinates, e.g. the
window's frame) it gets

- `output_id` (0 when the outputs share one blank, as on `nvidia_rm`, or
  the driver has no per-output blanks), `frame` and `device_frame` (that
  output in screen coordinates and in frame buffer pixels);
- `scan_start` and `period`: frames begin at `scan_start + n * period`
  (`system_time()` base). With `B_SCAN_TIMING_FROM_HARDWARE` the start is
  the hardware's own (`amdgpu_kms`, `B_GET_DISPLAY_OUTPUT_SCAN_LINE`); with
  `B_SCAN_TIMING_FROM_BLANK` it is when the flush thread (or the call itself,
  waiting for up to two frames when nothing was flushed for a second) saw
  the blank interrupt; neither flag: no blanks, `scan_start` is 0 and
  `period` the mode's;
- `generation`, which changes when outputs, layout or modes change.

`period` comes from the mode in whole microseconds, so a prediction drifts
(the X399's 3840x2160 mode is 16667.6 us, the call says 16667, ~70 us a
second); ask again at least once a second. A call takes 0.02 ms.

To keep a copy off the scan: start it right after `scan_start + n * period`
for a window near the top of the output, or once the scan has passed the
window's rows (`device_frame` gives the output's rows), and finish before the
scan comes back. On the X399 (nvidia_rm, 3840x2160 at 200 %,
`scan_timing_test retrace 120`), `WaitForRetrace()` woke 133 us after the
predicted start on average, 293 us at worst.

To simply wait for the next frame of the output a window is on,
`BScreen::WaitForOutputRetrace(frame, timeout)` (haiku#39) does the above:
it sleeps until that output's next `scan_start + n * period` (an answer is
kept for half a second, so a call costs no round trip and a short timeout
holds even when app_server would first have to wait for a blank), and falls
back to `WaitForRetrace()` where there is no timing. `B_WOULD_BLOCK` for a
timeout of 0, `B_TIMED_OUT` when the frame begins after the timeout.
`scan_timing_test output N [x y w h]` measures it, 2026-11-02:

| Machine, output | wake vs that output's frame start |
| --- | --- |
| X399, GTX 1070, one output (blank interrupt) | +12 / −40 us mean, worst 208 us (`WaitForRetrace()`: +108 us, worst 225 us) |
| Framework 13 (AI 340), DP-3 on the right (hardware scan start) | +3.4 us mean, worst +23 us |
| same desktop, `WaitForRetrace()` (main output's blanks) | −5197 us from DP-3's frame start |
| Framework 13, eDP panel | −429 us mean, worst −885 us |

The eDP panel's blank times jump by up to a millisecond between queries
(panel self refresh, probably), so any prediction from them is that far off;
the external monitors' are exact.

## Where the blanks come from

| Display | Driver | Source |
| --- | --- | --- |
| GTX 1070 (X399) | `nvidia_rm` accelerant | NVKMS vblank semaphore page, a polling thread in the accelerant (since 2026-09-18; it follows the blanks for a second after the last wait since 2026-10-19) |
| Radeon Pro WX 5100 (X399) and other AMD GPUs | `amdgpu_kms` accelerant (amdgpu_drm) | DRM vertical blank waits on the primary output's CRTC, a thread in the accelerant (the native `amdgpu` driver's frame counter on the boot frame buffer, measured below, was removed with that driver on 2026-10-13) |
| Cubie A7S | `sunxi_display` | TCON-TV1's vertical blank interrupt (GIC SPI 58) |
| Raspberry Pi 4 | `rpi_display` | the HVS frame counter of the channel feeding the first output shown, read by a kernel thread |

Shared pieces in `headers/private/graphics/common/`:

- `retrace_semaphores.h`: the semaphores a driver releases at each blank.
  Userland may not acquire a semaphore the kernel owns, so each team that
  asks gets its own, owned by that team. `Release()` is interrupt safe, lets
  every waiter go and leaves nothing for later ones.
- `retrace_follower.h`: a thread that follows a hardware frame counter for
  drivers without a usable blank interrupt. It looks closely only when the
  counter is due, and releases only when it saw the advance within a
  millisecond, so a wait never ends in the middle of a frame. It sleeps when
  nobody has waited for two seconds.

Limits: only `amdgpu_kms` has the per-output semaphores, so with several
monitors on the others the blanks are those of one of them (`nvidia_rm`: the
primary head; `rpi_display`: the first output shown) and windows on the rest
can still tear. No page flipping: the copy is timed instead, which works
while the copy outpaces the scan.

### WX 5100 on the X399, 2026-10-15 (the flush)

One DELL P2415Q on DP-1, 3840x2160 at 60 Hz, the desktop at 200 %. Five
targets (the screen and the four DisplayPort connectors), DP-1 at its own
blanks. From the syslog during `retrace_test draw 50 --size 3840x1080` and
`move 50 --size 1600x900`:

| Minute | Flushes | Rectangles | Behind the scan | Longest flush | Bands |
| --- | --- | --- | --- | --- | --- |
| drawing full screen | 3499 | 6950 | 0 | 6.6 ms | 2 |
| moving a 3200x1800 px window | 3569 | 11156 | 0 | 5.8 ms | 2 |
| idle desktop | 241 | 540 | 0 | 0.0 ms | 1 |

The drawing program ran at 123 to 142 full-screen frames a second (it no
longer waits), the window moved 115 to 144 times a second; the display
showed 60 of each. An earlier single-threaded build copied a 4800x2000 px
window in 9.2 ms.

With the scan line read from the hardware (22:12, the same two loads):
3503 and 3568 flushes a minute, 6866 and 10981 rectangles, 0 behind the
scan at either end, longest flush 10.0 and 5.4 ms. The DRM vblank
timestamps are 16.667 ms apart and mark the start of the active scan,
433 us after the blank's interrupt (62 blanking lines of 7.5 us): the
flush thread starts with that much head start before the scan reaches
row 0 (`retrace/vblprobe`).

Trap: a boot cut short by a power cycle leaves
`~/config/settings/kernel/drivers/amdgpu_drm.starting` behind, and the next
boot runs on the plain `framebuffer` driver with no retrace semaphore: the
flush then switches itself off (`vertical blank flush: no retrace
semaphore`) and everything is copied as drawn, as before.

### Torn frames counted at the WX 5100's scanout, 2026-10-16 00:10

The display controller computes a CRC of every frame it sends to the
monitor (DC's stream CRC; `DRM_HAIKU_IOCTL_CRC` in amdgpu_drm, over a
window of the frame since the Deskbar's CPU meter changes every 250 ms;
temporal dithering is switched to truncation while it runs). A frame made
of parts of two pictures (a tear) has a CRC that is no whole picture's.
`retrace/crcwatch` on the X399 reads the CRC after each blank;
`retrace/x399-crc-ab.sh` and `x399-crc-move.sh` run the comparisons,
switching the flush off and on with the `no_vblank_flush` settings file
(10 s, 598 frames each, the CRC window covering the whole test window):

| Load | Whole pictures | Flush off: torn frames | Flush on: torn frames |
| --- | --- | --- | --- |
| 3840x1080 window (the whole screen at 200 %) redrawn as fast as it can, no wait, two greys | 2 | 530 | 0 |
| 1600x900 window redrawn as fast as it can, no wait | 2 | 503 | 0 |
| 1600x900 window redrawn in updates | 2 | 0 (it asked for the blank) | 0 |
| 3840x1080 window redrawn in updates | 2 | 0 (it asked for the blank) | 0 |
| 1600x900 window with B_WAIT_FOR_RETRACE | 2 | 0 | 0 |
| 1200x700 window of stripes jumping 64 px to and fro, 100 moves a second | up to 8 (either place, the uncovered strips redrawn or not yet) | 574 | 0 |
| 1200x700 view of stripes scrolling 64 px to and fro, 115 scrolls a second | 4 | 445 | 0 |
| idle desktop | 1 | 0 | 0 |

Every frame the flush produced was one of the whole pictures. Its own
count agreed: 5 of 3068 flushes behind the hardware's scan line in the
redraw minute (window-frame rects at the top of the screen, copied 1.5 ms
after the blank while the test windows opened), 0 of 1826 in the moving
minute. The old code tears whenever a program draws without
B_WAIT_FOR_RETRACE, which is what moving windows, scrolling and most
drawing do; it already waited for the blank with it.

What the flush needed on the way there, each found by the CRC:

- it copies from a *shadow* of the back buffer, filled when a drawing op
  queues its area, so a drawing op under way does not get into a frame
  (3 to 8 % of the frames were made of both pictures before);
- two shadows, flipped at the blank: drawing ops write the current one,
  the flush copies the other, and neither waits for the other (waiting for
  writes had put 457 of 3064 copies behind the scan; skipping rects being
  written had shown a moved window without its uncovered strip);
- the flip comes 4 ms before the blank is due, so a large write that
  picked the old shadow is over when the copy starts (copies had begun
  with the scan at row 234). Since December 2026 it is 1.5 to 4 ms: what the
  longest write of the last 10 to 20 s took, or a whole screen at the slowest
  pace of these, and 1 ms more (`HWInterface::_FlipMargin()`). It is 4 ms
  until a large write told the pace, and for 300 flips after one that was
  late;
- the copy goes down the screen in bands of 64 rows across all rects,
  as the scan does (rects side by side had been copied one after the
  other, the later ones behind the scan).

### Framework 13, 2026-10-16 06:58 (the flush, two displays)

Radeon 760M (DCN 3.1) driving the 2256x1504 panel (eDP-1) and a 4K
monitor (DP-2), a 6096x2160 frame buffer, two flush targets at their own
blanks. The arm of the flush that the X399 could not show: the blank
interrupt of this GPU, and so the retrace semaphore, comes 0.3 to 0.65 ms
*after* the scan has begun (the hardware scan line was at row 46 to 128
when the semaphore woke the thread), and a core in a deep idle state took
up to a millisecond more to wake. The flush therefore wakes from the
hardware's scan-start time (the scan-line hook returns it with the frame
period), sleeps until 1.5 ms before the next scan and spins the rest, and
flips the shadows 4 ms before. Loads of `retrace_test` on both outputs:
3441 flushes a minute on DP-2 and 2028 on eDP-1 under window moves at 132
to 154 a second, redraws at 211 a second and scrolls at 135 a second;
before the wake change 67 copies began behind the scan on DP-2 (top rows),
9 on eDP-1; with it (07:40) 17 to 30 a minute on DP-2 (up to 0.19 frames,
the top rows) and 2 on eDP-1 remain: the copy still began up to a
millisecond after the predicted scan start there at times. Open: whether
the sleep overshoots further on that machine, the wait for a shadow write
under way, or the hook's scan-start time on DCN.

Two displays, 2026-10-16 11:33 to 12:11: the owner's photo of the external
display showed trails of a dragged window (its uncovered strips painted
back at earlier positions), then only when dragging a window from one
screen to the other. Cause: each output's flush thread flipped the two
shadows at its own blank, so one output could skip a generation and copy
it later, older content over newer. A flip now waits until every output
has copied the shadow about to be written again. After the reboot into
that build the owner reported it looks right ("Looks better now").
The laptop's frame buffer copies are slower than the X399's, so the
single-thread path now also copies all its rects in row bands across
them, as the worker path does.

The hardware cursor, 2026-10-16 14:18: under the owner's normal use the
laptop reported whole-screen (three-band) flushes beginning their first
band with the scan already 170 to 570 rows down, although the thread had
woken on time and waited for no shadow write. Timing the locks showed 1.8
to 3.8 ms spent taking the interface's read lock and the cursor lock. The
cause is the hardware cursor, which the X399's DCE display block does not
offer: `AccelerantHWInterface::MoveCursorTo()` took the interface's
*exclusive* lock for the accelerant's move hook, and Haiku's `rw_lock`
blocks new readers while a writer waits, so every mouse move made the
flush thread (and any window about to draw) wait for the slowest drawing
under way. The move and show hooks are now serialized by a mutex of their
own; setting the cursor shape keeps the exclusive lock.

### Framework 13, 2026-11-03 (shadows the GPU fills)

The CPU used to copy every drawn area from the back buffer into the
flush's shadow, as much again as the drawing itself for bitmaps. With
`B_CREATE_FRAME_BUFFER_SHADOW` and `B_COPY_FRAME_BUFFER_SOURCE` (master
43172b3276 for nvidia_rm; since this date in `amdgpu_kms`) the back buffer
is a buffer the GPU reads and the GPU's copy engine fills the shadows. On
`amdgpu_kms` the engine is SDMA; the shadows are in video memory on a
discrete card and in system memory on an APU, whose video memory is a
carve-out of the same RAM: SDMA copied at 18 GB/s either way on the
Ryzen AI 5 340's 840M (`amdcopytest`), so there they leave the 512 MB
carve-out alone and the CPU still copies small updates (under 64K
pixels) itself, where the engine's round trip (about 50 us) takes longer.

At 9935x2160 over three displays at 175%, 12 s profiles of app_server
under the same loads (a big Tracker window hidden and shown, moved, a
scrolling Terminal) went from 24, 24 and 52 % of the window threads'
time in the copy to the shadow to 7, 8 and 14 %, mostly the submissions'
ioctls; the Terminal's window thread from 4.5 to 2.6 s of CPU. The
longest flush went from 10.1 to 4.9 ms. `nvflushcheck` (it now clones
`amdgpu_kms` too, and takes fractional scales) read the frame buffer
right in 27 of 27 steps, after a display sleep, and with
`no_device_copy`.

### GTX 1070 on the X399, 2026-10-19 (the flush at every fourth blank)

The owner found window drags choppy with the GTX 1070 back in the X399
(two P2415Q at 200 %, a 7680x2160 frame buffer, one flush target for the
whole screen at `nvidia_rm`'s one semaphore). Every syslog report of the
running boot said `period 58.967 ms`; during a minute of `retrace_test
move` (152 moves a second) the flush copied 900 times, 15 a second: at
every fourth blank. The semaphore itself was fine (`retrace_test blanks`:
60.00 Hz). Two faults made it:

- The flush measured a frame's time as the time between two of its wakes,
  taken when the wait had begun in the first half of it. But it sleeps
  until 4 ms before the blank it expects before it waits, so that held
  only for waits that missed one or more blanks: the measurement could
  only ever take a multiple of the frame, and once it had one, the flush
  slept until the blank that period predicted and never saw a shorter
  interval again. The frame's time now comes from the timing the display
  is driven with (the mode's for the screen's target, the output's for an
  output's); the last blank only says where the frames begin, and for a
  second at most.
- `nvidia_rm`'s thread took 1000000 over the refresh rate as the frame's
  time, but the rate is in thousandths of a hertz (as NVKMS has it), so it
  never slept until just before the next blank; between waits it fell into
  its idle look every 10 ms, which takes the frame count after its sleep as
  the last blank. A wait begun after about 10 ms of the frame got the blank
  after the next one (`retrace/vblaim`: a wait begun 12.7 ms after a blank,
  where the flush begins its own, woke two frames later in 120 of 120
  rounds; at 9 ms and less, one). The thread now follows the blanks for a
  second after the last waiter, with the right frame time: 120 of 120 woke
  one frame later at every delay up to 15.5 ms.

With both (`vblank-period`, power cycled 14:57): 3600 flushes in the
minute of moves, every blank, period 16.667 ms from the mode, none behind
the scan, the longest 2.3 ms.

### Cubie A7S, 2026-10-15 23:28 (the flush, ARM64)

DisplayPort 1920x1080 at 60 Hz, `sunxi_display`'s TCON interrupt semaphore,
one target for the screen (no per-output or scan-line hooks there), the
arm64 app_server repacked into the board's package
(`retrace/cubie-vblank-run.sh`, `cubie-vblank-test.sh`):

| Minute | Flushes | Rectangles | Behind the scan (estimated) | Longest flush |
| --- | --- | --- | --- | --- |
| 1900x1000 window redrawn as fast as it can, no wait | 3564 | 4865 | 0 | 2.6 ms |
| 1200x700 window dragged | 3566 | 10630 | 0 | 3.0 ms |
| the tests before | 1324 | 3419 | 1 | 2.9 ms |

The program redrew 147 times a second and moved the window 111 times a
second; the display showed 60 whole frames of each.

### Waiting for a predicted scan on the X12, 22 December 2026

The flush thread sleeps on its semaphore until an update is queued.
When scan timing is available, it aims to begin copying 500 µs before
the next scan. Previously it woke 1,500 µs before the scan and repeatedly
read the clock for up to 1,000 µs. An update confined to the bottom
120 rows could spin another 500 µs while holding the display and cursor
locks. The X12 logged about 245 flushes per minute during one quiet period
and 2,700 per minute during an active one. At 45 flushes per second, a
1,430 µs wait per flush alone could consume 6.4% of one core.

The prototype keeps the same copy deadline and 4 ms shadow flip. Each
output starts with the old 1,000 µs wake margin. It tracks how late the
last sleep returned, allowing an extra 64 µs and reducing the margin by
at most one eighth per sleep. A delay of 250 µs or more at either the
flip or the final wake restores the full margin for 120 timely wakes.
This protects outputs with variable wake latency. For bottom-row updates
the thread reserves the shadow, releases the queue lock and sleeps until
the predicted scan start before acquiring the display and cursor locks.
The next scan has to cross most of the display before reaching those rows.

Build `device_copy_retry_test` and run it with `--scan`. This uses
app_server's flush code with a simulated 60 Hz output, a scan-line hook
and two in-memory shadows. It checks the first retrace, idle behavior,
180 top-row and 180 bottom-row updates, comparing the complete output
with the back buffer after each draw. It reports flush-thread CPU time
and when the fake device started each copy relative to the nearest
simulated scan. The ordinary test still exercises recovery after failed
device copies.

On the X12, two runs per build in opposite orders gave the following
mean CPU times. All 720 revised updates produced the expected pixels and
started on the intended side of the simulated scan. One baseline top-row
copy began late.

| 64 × 16 update | Previous | Revised |
| --- | ---: | ---: |
| At row 0 | 930 µs | 208 µs |
| At row 450 | 1,432 µs | 150 µs |

An initial version let the margin shrink even with inconsistent wake
times. Under x86-64 QEMU that version started 14 of 360 top-row copies
late, compared with four in its baseline. With the recovery interval
above, all 360 top-row copies in a second pair of runs began before the
simulated scan, and one baseline copy began late. QEMU used more of
the initial margin than the X12. These measurements reflect scheduler
behavior on one host. Check the real output's late-copy reports as well.

**Live X12.** The updated prototype app_server ran on build 4605 with
Iris Xe, 1920 × 1280 at 60 Hz and 150% scale. A monitoring client
registered for screen changes to force buffered presentation, without
requesting a screen capture. It drew a 940 × 40 logical strip at y=14
and y=809, then stopped observing and repeated the top strip. The
84,600 device pixels exceed the compositor's small-update threshold.
Each pass changed a marker 150 times and checked the marker in the
published display buffer. All 1,350 updates in three runs arrived.
The last Vulkan frame was buffered in both observed passes and direct
again in the third pass each time.

Across the three runs the output threads used 203–214 µs per top update
and 150–176 µs per bottom update, including other display activity.
An earlier test with a 100 × 36 window exercised small CPU draws. Its
last-Vulkan-frame flag stayed direct, so that flag alone cannot identify
how a small update was presented.

The X12 logged three scan-position warnings during testing, one during
the small test and two during the larger tests. All three reported the
initial wake 500 µs before the predicted scan start. One bottom copy
began with the scan already past the changed rows, another with the scan
inside them. The top copy ended with the reported scan at row 1152. The
marker check verifies arrival in display memory and cannot exclude tearing.
The following minute reported 538 flushes with none behind the scan.
Three quiet eight-second intervals after the restart showed 0.3–0.4%
total CPU and 26–27 ms of output-thread CPU per interval. The mix of
open applications changed during the restart. There was no matched live
baseline with the previous server. Check this
on other displays, especially after deep idle and with multiple outputs,
before integration.

## Checking it

`retrace_test` (in `src/tests/servers/app/retrace`, in the Cubie lab image):

```
retrace_test blanks 5 [--line sunxi]
retrace_test draw 5 [--no-wait] [--update] [--size WxH] [--line ...]
retrace_test move 10 [--size WxH]
retrace_test scroll 10 [--size WxH]
retrace_test lines --line sunxi
```

`retrace_test draw --update` waits for each `Draw()` (the window's thread)
so that every frame is a real update.

`move` drags a window of stripes across the screen and back as the mouse
would (a move every 4 ms); `scroll` scrolls a view of stripes up and down.
Both are for watching the display (or its capture) for tears and for the
flush statistics in the syslog.

`blanks` measures the semaphore's rhythm. `draw` draws a full bitmap a frame
and calls `Sync()`. With `--line`, both tell where the scan was when the wait
or the copy ended, as a fraction of the frame from the start of the blank:
copies that waited end early in the frame, ahead of the scan; without the
wait, they end anywhere. The frames alternate between two greys, so a
capture of the display shows a torn copy as both at once.

### WX 5100 on the X399, 2026-10-12

(With the native `amdgpu` driver and the `framebuffer` accelerant, both
since removed, and `--line amdgpu`, which went with them.)

The boot frame buffer is 1600x1200, shown on a 3840x2160 timing (2222
lines, 60 Hz).

| Test | Result |
| --- | --- |
| blanks | 300 in 5 s, 16.667 ms apart (60.00 Hz), deviation 0.115 ms, no timeouts; every wait ended within 3 % of a frame after the blank began |
| draw 600x400, wait | 60.0 a second; copies ended at 3.4 % (median) to 5.4 % (max) of the frame, before the scan reached the window |
| draw 600x400, no wait | 1240 a second; copies ended evenly across the whole frame |
| draw 780x540, wait / no wait | 60.1 a second, by 8.1 % / 544 a second, anywhere |
| draw --update, wait / no wait | by 4.9 % (one of 329 at 21 %) / anywhere |

The `amdgpu blanks` thread used 0.24 s of processor time in about four
minutes, mostly while the tests waited.

### Cubie A7S, 2026-10-12

DisplayPort 1920x1080 at 60 Hz (1125 lines); TCON-TV1 counts lines from the
start of the vertical sync, the blank starts at line 1121.

| Test | Result |
| --- | --- |
| blanks | 300 in 5 s, 16.667 ms apart, deviation 0.003 ms (an interrupt, not polling), no timeouts; waits end 6 to 14 lines into the blank |
| draw 640x480, wait / no wait | 60.0 a second, copies ended by 11.7 % of the frame (about 4 times the scan's speed) / 504 a second, anywhere |
| draw 1600x900, wait / no wait | 59.9 a second, by 27.8 % (3 times the scan's speed) / 150 a second, anywhere |
| draw --update, wait | 60.3 a second, by 11.3 % (one of 302 at 64 %) |

The NanoKVM's capture of the DisplayPort output (`retrace/kvm-tear.py`
in the lab: frames alternating between two greys, a capture showing both is
torn):

| What alternates | Torn captures |
| --- | --- |
| retrace_test 1600x900, B_WAIT_FOR_RETRACE | 0 of 437 |
| the same without | 413 of 430 |
| airTime full screen, 1080p30, retrace waits | 2 of 446 (one event: its render threads ran late once) |
| the same with AIRTIME_NO_VSYNC / airTime 1.0.0-18 | 337 of 445 / 312 of 445 |
| MediaPlayer, 360p30 | 0 of 495 |

Frames dropped, 10 s of 1080p30 H.264 (300 frames), runs interleaved; the
board idles near 78 C and was throttled (level 5 to 8 of 8) throughout, so
these are not full-speed numbers: MediaPlayer in a window 164 / 318 / 194
without the wait, 166 / 265 / 193 with it; airTime 0 and 0 either way. The
wait costs a frame's drawing up to one refresh: at 30 frames a second on a
60 Hz display that fits while drawing and copying take less than about
30 ms a frame, and app_server's scaled 1080p drawing on the Cubie is close
to that.
