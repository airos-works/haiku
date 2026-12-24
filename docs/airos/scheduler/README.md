# Scheduler and CPU clock measurements

How air/OS places CPU-bound work and how fast the clocks follow it, measured on
three machines (November 2026):

| Machine | CPU | Cores | Clock control |
| --- | --- | --- | --- |
| X399 workstation | Threadripper 1950X (Zen 1) | 16 cores, 32 threads | amd_pstates Zen 1 P-states (measured: kept at P0), ACPI C1 + CC6 |
| Framework 13 | Ryzen AI 5 340 (Krackan) | 3 Zen 5 + 3 Zen 5c, 12 threads | amd_pstates (CPPC, hardware chooses) |
| ROCK 5 ITX | RK3588 | 4 Cortex-A76 + 4 Cortex-A55 | none (firmware clocks: about 2.2 and 1.8 GHz) |

## Tools

- `schedperf` (`schedperf.c`): the work is either a chain of dependent
  additions (one per clock cycle on all these cores, so additions per
  microsecond read as the clock the thread really got) or, with
  `SCHEDPERF_WORK=mixed`, typical integer code (independent arithmetic, loads
  from a 256 KiB table, a data-dependent branch), where big and little cores
  differ by much more than their clocks.
  - `cpus`: each CPU's speed, pinned to it
  - `ramp [cpu] [runs]`: speed in 1 ms steps after 1.5 s idle (t90 = ms to 90 %)
  - `place N [s]`: N busy threads: total and per-thread speed, the CPUs they
    used, moves between CPUs and between cores
  - `burst P W F [bg] [prio]`: a job of W us (at top speed) every P ms, alone
    or next to `bg` busy threads: duration percentiles, share of the job run on
    slow cores, moves during jobs
  - `wake [n] [bg]`: latency from `release_sem()` to the blocked thread running
  - `topo`, `mode lowlat|powersave`
- `suite.sh [label]`: all of it in both scheduler modes, `R` result lines.
- `energy.sh`: socket power (amdgpu sensor) for idle, one busy thread, a light
  periodic load and six busy threads.
- `kswap.sh <kernel> <rev> [path=file ...]`: on the machine, repacks the
  active haiku package with a test kernel (and add-ons) under a new revision
  and installs it with pkgman; the previous state stays in the boot menu.
- `schedperf power <s> [threads]`, `energy`, `pstates on|off`, `cpuflip a b s`:
  AMD package energy (amd_pstates' `amd_energy` syscall), Zen 1 P-state
  scaling switch, and disabling/enabling CPUs as s2idle does.
- `pstate-ab.sh`: Zen 1 P-state scaling off vs on in one boot.
- `wakelat.c`: wake-up latency while threads of priority 1 keep every CPU
  busy (#135): `pingpong N s [prio]` (two threads bounce a semaphore),
  `timer N s interval [prio]`, `fair N s`, `share ...` (work done by
  threads that sleep in turn next to busy ones), `mode lowlat|powersave`.
- `cputype.c`: CPUID core type of each CPU (pinned; `get_cpuid()` answers for
  the CPU it runs on).
- `build.sh`: cross-builds them against a configured build dir.

## What was wrong, what changed

| Problem | Machine | Fix |
| --- | --- | --- |
| Every SMT thread was its own core (Zen topology read from the APIC ID width) | X399, laptop | CPUID 0x8000001E threads per core |
| Zen 5c cores looked like Zen 5 | laptop | CPUID 0x80000026 core type -> capacity 768/1024 |
| Two busy threads on the halves of one core, other cores idle | X399, laptop | quantum end on a shared core moves to an idle core |
| Interactive thread got an idle little core while busy threads held the big ones | ROCK 5 | preempt a lower priority thread on a core at least 1.5x faster, or use the idle half of a faster core |
| Busy threads bounced big -> little at every wake-up of another thread | ROCK 5 | leave a faster core only if the rest of its load keeps it busy |
| Power saving: N busy threads stayed packed on one processor | all | requested load; overloaded cores spread |
| Power saving froze arm64 (`pack_irqs()` endless loop, interrupts cannot move) | ROCK 5 (stock kernel too) | stop at an interrupt that stays put |
| Power saving capped AMD at the guaranteed clock (2.0 of 4.8 GHz) | laptop | boost allowed, EPP balance_power |
| Low latency kept idle Zen 1 cores in C1 (CC6 declared 400 us): no boost headroom | X399 | deep states after long idle periods (10x exit latency; 2x since 2026-12-23, below) |
| Power saving on big.LITTLE packed busy threads onto little cores for good | ROCK 5 | slowest cores for small tasks, misfit threads move up, hysteresis down |
| A thread pinned to a CPU being disabled found no core (assert) | laptop s2idle | clear the CPU's enabled bit before removing it |
| Zen 1 had no P-state driver | X399 | amd_pstates drives P0-P2; measured not worth it, stays at P0 |

## Results (mixed work, units per second; higher is better)

X399, low latency:

| | stock | now |
| --- | --- | --- |
| 1 thread | 8 030 | 8 940 |
| 16 threads | 107 000 - 124 000 | 138 900 |
| 32 threads | 183 900 | 183 300 |
| 3 ms job every 16.7 ms, idle machine | 2.89 ms (add chain) | 3.25 ms mixed, was 3.67 |
| wake-up latency p50 / p99 | 8 / 10 us | 8 / 10 us |

Framework 13 (Ryzen AI 5 340):

| | stock | now |
| --- | --- | --- |
| low latency, 3 threads | 40 200 | 44 900 (all on Zen 5) |
| low latency, 6 threads | 55 800 | 76 600 |
| low latency, 12 threads | 100 700 | 100 700 - 101 500 |
| low latency, 3 ms job next to 6 busy threads | 7.65 ms | 5.8 ms |
| power saving, 1 thread | 7 570 at 3.75 W | 11 070 at 4.72 W |
| power saving, 6 threads | 7 420 (one CPU) | 66 400 |
| clock ramp after idle (t90) | 2-6 ms | 2-3 ms (CPPC, hardware) |

ROCK 5 ITX, low latency:

| | stock | now |
| --- | --- | --- |
| 4 threads | 22 640 | 22 730 |
| 5 threads | 24 560 | 24 600 |
| 3 ms job next to 4 busy threads, p50 | 14.45 ms (on an A55) | 2.81 ms |
| same at B_DISPLAY_PRIORITY | 14.46 ms | 2.80 ms |
| power saving mode | froze the machine | works |
| power saving, 4 threads | (froze) | 22 750 |
| power saving, 3 ms job alone / next to 4 / next to 8 busy threads, p50 | (froze) | 2.8 / 2.8 / 2.8 ms |

X399, Zen 1 P-state scaling (package energy counter), low latency:

| | P0 always | scaling P0-P2 |
| --- | --- | --- |
| idle | 32.3 W | 31.9 W |
| 1 ms job every 16.7 ms | 1.14 ms, 33.1 W | 1.81 ms, 31.8 W |
| 4 ms job every 16.7 ms | 4.42 ms, 35.3 W | 6.70 ms, 34.2 W |
| 90 % speed after idle | 1 ms | 10-13 ms |
| power saving mode, 4 ms job | 4.22 ms, 31.1 W | 6.25 ms, 31.7 W |

So Zen 1 stays at P0 (idle cores sleep in CC6; Precision Boost above P0).

## Master verified (17df11689f, 2026-11-09)

Each machine ran master's own build (`suite.sh` in both modes, then two
sleep-like CPU off/on cycles with a pinned thread in both modes):

| | X399 | ROCK 5 |
| --- | --- | --- |
| low latency: 16 / 4 busy threads | 137 300 | 22 730 |
| low latency: 3 ms job idle / next to all-but-one cores busy (p50) | 2.98 / 5.48 ms | 2.79 / 2.78 ms |
| power saving: 3 ms job next to 4 / 16 busy threads (p50) | 3.19 ms | 2.79 ms |
| wake-up latency p50 (idle) | 7 us | 4 us |
| CPU off/on cycles | pass | pass |

The laptop's packages are byte-identical to master but for the kernel's
build date; its last full suite ran on the build before the EPP change, the
EPP change itself was measured separately (see above).

## Interactive threads under load (master e0f9ff15cf, 2026-11-09)

Two more fixes: a woken thread gets its full priority back (the additional
penalty grew with every wait and was never cleared), and in power saving a
thread that did not fit a slower core stays on faster ones (5 s, renewed
while it works), instead of bouncing with its noisy load measurement.

| | before | after |
| --- | --- | --- |
| wake-up p99, every core busy: ROCK 5 / laptop / X399 (low latency) | 2 400 / 3 200-4 500 / 5 300 us | 5 / 5 / 4 us |
| same, power saving: ROCK 5 / laptop | 11 000-20 000 / 8 500-13 100 us | 8 / 5 us |
| ROCK 5, 3 ms job next to 4 busy threads, p95 (low latency / power saving) | 14.6 / 14.6 ms | 2.80 / 2.82 ms |
| X399 / laptop, 3 ms job next to all CPUs busy, p95 | 9.3-10.8 / 10.5-11.5 ms | 5.73 / 5.80 ms |

Throughput unchanged on all three; CPU off/on cycles pass.

## arm64 idle power-down (master dfd3a6529d, 2026-11-09)

The ROCK 5's clocks stay fixed (see below), so its idle cores now power
down instead: PSCI CPU_SUSPEND with the device tree's power-down state
(RK3588: 0x10000, `local-timer-stop`), resumed through an identity-mapped
trampoline. A core powers down only with no timer due on it and after long
idle periods; CPU 0 (device interrupts) stays in WFI. `schedperf
idlestats` shows per-CPU counts and time, `schedperf powerdown on|off`
compares, `cpu_power_down` in the kernel settings switches it at boot (on
by default only on the RK3588).

| ROCK 5, idle desktop, 60 s | low latency | power saving |
| --- | --- | --- |
| time the 7 non-boot cores were powered down | 43 % (the 3 idle A55s: 100 %) | 71 % |
| wake-up latency median, power-down on / off | 4 / 4 us | 7 / 4 us |

Suite, CPU off/on cycles and a 10 minute soak of mixed load (about 1270
power-downs, none refused) pass; throughput unchanged. Not measured in
watts: nothing meters the board.

## Wake-ups next to busy threads of priority 1 (#135, 2026-11-17)

With every CPU busy at priority 1, a thread that woke up often (a request
every 100 us) now and then waited a whole quantum: its effective priority
had come down to 1. GoesAway() added to the additional penalty at every
wait (priority 10 went 10, 9, ... 1 over ten wake-ups), and the time it
ran added up over waits shorter than half a quantum until it made one;
CancelPenalty() only runs after longer waits. Now only running time counts,
and a wait makes up for the time run. Separately, reschedule() could leave
its own CPU's invoke_scheduler set, which kept other CPUs from sending it
an ICI until its next interrupt.

| | CI kernel (+2743) | fixed |
|---|---|---|
| X399 TCP request/response, 32 loops: per s, p99 | 1 720, 4 176 us | 8 471-8 569, 429-533 us |
| X399 same, power saving | | 8 990, 266 us |
| X399 wakelat pingpong 32 10: per s, over 1 ms | 2 269, 9.4 % | 246 558, 0.004 % |
| X399 wakelat timer 32 4 200: p99 | 3 295 us | 6 us |
| QEMU 8 vCPUs pingpong 8: p90 / over 1 ms | 2 537 us / 10.5 % | 32 us / 0 |
| QEMU pingpong 24 (more busy threads than CPUs), over 1 ms: penalty fix alone / both | 50 | 0 |

A ping-pong pair that keeps a CPU busy all the time is still penalized
down to priority 1 on purpose (the X399 instrumented run: every late
wake-up left was such a thread), so `wakelat pingpong` with more busy
threads than CPUs still shows some quantum-long waits.

## The core idle longest, not the one that went idle last (#356, 2026-12-22)

Low latency, cores of one speed: `find_idle_core()` now gives the core that has
been idle longest. The one that went idle last was often the core of a busy
thread that waited for a moment; it then found its core taken and moved to a
cold one. X399, Speedometer 3.1 in Summit, three engine builds (3 to 4 runs
each, except for the first counts):

| | before | after |
| --- | --- | --- |
| Speedometer 3.1, three engines | 13.55 / 13.57 / 13.83 | 14.20 / 14.27 / 14.63 |
| the page's main thread changed cores, per run | 616 | 26 |
| `place` 1 - 32 | | within 0.5 % |
| 3 ms job every 16.7 ms, p95 | 3.15 ms | 2.98 ms |
| `wake` p99, idle | 8.0 us | 8.5 us |
| `wakelat pingpong 16`, per s (4 runs) | 78 800 - 162 700 | 67 600 - 75 700 |
| package power: idle / 1 ms job every 16.7 ms | 32.5 / 32.6 W | 32.9 / 33.7 W |

Pairs of threads that only wake each other lose, as they start further apart.
A free core on the same L3 for a thread that finds its own taken gave 14.13,
sparing the cores that went idle in the last 5 ms 13.93, both together 14.17.

## Threads that wait often, or answer each other (2026-12-24)

Findings of the performance review. KVM guest with 8 CPUs on a busy host, so
all numbers vary by about 30 %; nothing here was run on real hardware yet.

- The additional penalty (busy threads go down to priority 1 and back in turns)
  stayed over waits shorter than half a time slice. It is reset by every wait
  now; the penalty for used time stays.
- Two threads that answer each other use up no time slice, and could keep a
  processor from a third one of the same or higher priority. Each CPU looks
  every 5 ms for a thread that waited 20 ms only because of its penalty, or
  500 ms with a lower priority (`CPUEntry::_OverdueThread()`).
- The heap of the busy cores is ordered by requested load.

| | before | after |
| --- | --- | --- |
| lateness of 4 threads, 300 us work / 200 us sleep, 8 busy at priority 1 | 1070, 1619 us | 37, 53, 65 us |
| same, power saving | 1442 us | 39 us |
| thread of priority 10 next to a pair of priority 5, one CPU: share | 0 % | 26 - 53 % |
| next to a pair of priority 10: longest wait | 372 ms | 23 - 32 ms |
| thread of priority 5 next to a pair of priority 10: share | 18 % | 0.4 - 20 % |
| 24 busy threads on 8 CPUs, most to least work | 3.2, 4.2 | 1.4, 1.2, 1.5 |
| 48 on 16 CPUs | 9.0 | 1.4 |
| 12 on 8 CPUs | 2.5, 2.7 | 2.2, 3.0, 2.4 |

`src/tests/system/kernel/scheduler_answering_pair_test` checks the second. Left:
12 threads on 8 CPUs stay where they are, so four have a CPU to themselves and
eight share one; and round trips of unpinned pairs still take 70 - 100 ms once
in a while (3 of 12 runs of 3 s), which has not been explained.

## Open

- The ROCK 5 has no DVFS at all: the A76 and A55 clusters stay at the
  firmware's clocks (about 2.2 and 1.8 GHz). Lowering them usefully needs
  SCMI clock calls to the trusted firmware and drivers for the RK8602 (I2C)
  and RK806 (SPI) regulators; clocks alone save next to nothing, as idle
  cores are clock-gated anyway. Left open by the owner's decision
  (2026-11-09) until it can be measured: nothing meters the board's power.
  Idle cores do power down now (above).
- Idle power-down only while no timer is due: a broadcast timer (CPU 0
  waking the others) would let the big cores, which usually have one,
  power down too.
- arm64 cannot route interrupts to other CPUs (`arch_int_assign_to_cpu()`).
- 2026-11-08 ~09:00 UTC the Framework 13 panicked ("core != NULL" in
  power_saving.cpp choose_core) going to sleep while schedperf had a thread
  pinned to a CPU: fixed (enabled bit cleared before the CPU's core goes),
  verified with `cpuflip` on the X399 and on the laptop (sleep-like cycles
  in both modes, then the whole suite).
- power_daemon crashed at boots with the lid closed on an external display
  (stock kernel too): BApplication reconnected a never-connected BServer
  while its event loop connected it; fixed, two clean boots.
- Power saving on the laptop: EPP 0x80 (balance_performance) drew the same
  power as 0xbf and ramps faster; a thread starts on a Zen 5c core and moves
  to a Zen 5 once its load shows it does not fit (90 % speed after 0.3-0.4 s,
  50 % after 1-2 ms).
- Disabling and enabling CPUs hundreds of times a second in low latency mode
  hangs the stock kernel too (X399); a sleep-like cycle is fine.

## Deep sleep sooner in low latency mode (2026-12-23, #358)

Low latency mode let a CPU into CC6 only after recent idle periods of ten times
its exit latency, 4 ms on the X399. During Speedometer half of all idle time
then went to C1, and Precision Boost had less room. It is twice the exit latency
now, as in power saving mode. X399, both settings on one kernel, alternating:

| | 10x | 2x |
| --- | --- | --- |
| Speedometer 3.1 (Summit), 10 runs each | 14.19 | 14.55 |
| idle time spent in C1 during it | 48 % | 5 % |
| 1 / 4 / 16 / 32 busy threads | 8 760 / 34 770 / 136 810 / 182 110 | 9 090 / 35 120 / 138 940 / 182 070 |
| 3 ms job every 16.7 ms, p50 / max | 2.97 / 3.88 ms | 2.87 / 3.12 ms |
| idle / 1 ms job every 16.7 ms | 32.7 / 33.8 W | 29.4 / 30.1 W |
| thread waking every 1 ms, machine idle, p50 / p99 | 6 / 7 us | 18 / 264 us |
| same, every CPU busy, p99 | 10 us | 8 us |
| 8 timer threads at 1 kHz, p50 / p99 | 4 / 6 us | 15 / 16-166 us |

The price is the wake-up time of CPUs that sleep deeply, at most 0.47 ms here.
Not measured on other machines with ACPI C-states.
