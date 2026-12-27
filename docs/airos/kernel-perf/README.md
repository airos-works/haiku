# Kernel scalability measurements (airos-works/haiku #96-#101)

`kperf.c` is the benchmark used for the kernel lock and VM work of November
2026: mutex convoys (#96), per-CPU page caches (#97), file fault-around and
read-around (#98), anonymous multi-page faults and 2 MiB pages (#99) and the
page daemon (#100). Every result is one line `KP <test> <args> <value> <unit>`.

| Test | What it does |
|---|---|
| `faultthr N [MiB]` | N threads of one team each touch their own fresh area |
| `faultteam N [MiB]` | the same with N separate teams |
| `stat N [path]` | N threads `stat()` one path for a second |
| `areas N` | N threads create, touch and delete small areas |
| `malloc N` | N threads run a malloc/free mix |
| `retain MiB KiB` | fill MiB in KiB blocks, free them, sample resident memory while idle and after the next allocation |
| `anon MiB [N]` | touch fresh anonymous memory, walk it, unmap it |
| `filemap path` | map a cached file and read every page |
| `exec N` | fork + exec `/bin/true` |
| `daemon MiB s` | keep touching memory; CPU time of the page daemon |
| `verify MiB rounds` | anonymous memory keeps its contents |
| `mapwrite path MiB` | writes through a shared file mapping reach the file |
| `pressure anonMiB fileMiB path rounds` | anonymous memory plus a mapped file larger than what is left: page contents under heavy eviction, and how long it takes |
| `large MiB` | the same area with and without `B_LARGE_PAGES_AREA`: touch time, a random walk (TLB reach), fork with copy-on-write, shrinking, `mprotect()`, deletion |
| `advise MiB` | an overcommitting mapping with and without `madvise(MADV_HUGEPAGE)`: touch time, a random walk, discarding parts and all of it with `MADV_FREE`, a hole in the middle |
| `lsteps MiB mode` | the large-page steps one at a time (mode bits: 1 fork, 2 child writes, 4 parent writes, 8 resize, 16 mprotect) |

## Running it in QEMU

`build.sh` cross-compiles it against a configured build directory's libroot.
The QEMU harness boots a copy of an image that runs a test script from a
fourth NVMe disk at boot (the `iotest` launch job of the #102/#103 work, see
`/data1/scratch/io-build/UserBuildConfig` on the build server) and powers off:

```
./build.sh
./mksuite.sh suite.sh               # suite-head.sh + kperf (base64) + suite-tail.sh
IMAGE=haiku-nightly.image SCRIPT=suite.sh ./qemu-run.sh <name>
```

`tail-check.sh` (correctness under pressure), `tail-press.sh` (pressure only)
and `tail-large.sh` (large pages) replace `suite-tail.sh` as the second
argument of `mksuite.sh`.

Run A and B images side by side (two `qemu-run.sh` at once) when the build
server is busy: timings of one run against an earlier one varied by up to 5x
on the shared host, side-by-side runs did not.

## Descriptor and process scaling, 27 December 2026

Five changes in the shared x86-64 and ARM64 kernel address costs that grow
with the highest descriptor, the number of open files or threads, or past
thread churn. These were selected for reproducible scaling problems in
event loops, process launch and monitoring. Their ranking depends on the
workload. The fork already includes the
[heterogeneous scheduler and idle changes](../scheduler/README.md).

| Operation | Before | After | Speedup |
|---|---:|---:|---:|
| One zero-timeout `select()` on writable pipe FD 8190 | 256 µs | 3.50 µs | 73× |
| One `close_range(128, 8189, 0)` on empty slots | 704 µs | 18.9 µs | 37× |
| One listing of all teams after repeated thread churn | 264 µs | 18.5 µs | 14× |
| Allocate 4,096 descriptors with `dup()` | 9.59 ms | 1.43 ms | 6.7× |
| One listing of a main thread and 512 suspended threads | 2.11 ms | 0.320 ms | 6.6× |

### Reproduction and limits

Build `jam kernel_scaling_test` and run `./kernel_scaling_test` in an isolated
guest. The default checks descriptor reuse, a nonzero duplicate minimum,
close-on-exec across fork and exec, resizing, sparse and dense sets,
out-of-range bits, invalid descriptors, team order, interleaved thread readers
and a thread exiting mid-list. Use `./kernel_scaling_test --bench` for five
samples after 30,000 short-lived threads. It prints batch times in µs. Divide
by 2,000 for select, 1,000 for range close, 200 for teams and 100 for threads.
The dup batch excludes closing the descriptors. Use the same binary on both
kernels. The test requires an FD limit of 8,192.

The table compares kernels built from `e5a06098ef` and `ebce3f2777` with
the same userspace, in two x86-64 KVM guests on a shared Xeon E5-2650 v4
host, eight vCPUs and 4 GiB per guest. Medians of ten samples per kernel
from two invocations each, run in A/B/B/A order. The guests had already
run one benchmark apiece. The thread ID counter keeps advancing between
runs. On the first benchmark after boot the team listing took 142 µs vs
24.8 µs. Linux and XNU were source comparisons only.

Small workloads varied with host placement. A low-numbered pipe select
went from 1.21 to 1.39 µs in the initial control batches, then 1.26 to
1.19 µs with both guests restricted to the same host CPU set. A separate
100 × fork/exec of `/bin/true` took 328 vs 342 ms at the default FD limit
and 400 vs 372 ms at 8,192. These runs establish no consistent change in
ordinary application launch time. The large ratios above apply to the
specified operations only.

Both cross-builds passed. The x86-64 guest also passed
`pipe_fd_table_full_test` and `select_wakeup_test` including concurrent
close and dup2. QEMU ARM64 (four Cortex-A72s, TCG) ran the correctness
tests without using emulated timings for speed comparisons. Its older
test image logged missing optional libraries for SSH and fonts. The tests
ran via the serial console. Native ARM64 and x86-64 measurements remain open.

### Kernel comparison

* [Linux file tables](https://github.com/torvalds/linux/blob/v6.18/fs/file.c)
  track a starting FD and scan the close-on-exec bitmap.
  [XNU file tables](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/kern/kern_descrip.c)
  use `fd_freefile` and `fd_afterlast`. air/OS now keeps a lower bound on
  free slots, installs flags with the descriptor, and skips holes under
  one lock, releasing it for close callbacks.
* [Linux select](https://github.com/torvalds/linux/blob/v6.18/fs/select.c)
  works by mask words.
  [XNU select](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/kern/sys_generic.c)
  counts set bits before registration. air/OS now registers one entry per
  distinct selected FD and keeps up to 16 entries inline. Large dense
  selections also need a compact array of FD numbers.
* [Linux procfs](https://github.com/torvalds/linux/blob/v6.18/fs/proc/base.c)
  seeks populated PIDs and steps through threads.
  [XNU process listing](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/kern/proc_info.c)
  traverses process lists. air/OS keeps its one-result-per-call ABI, using
  an ordered index alongside the team hash and a per-team hint for sequential
  thread readers. Concurrent readers can still force the previous list scan.

## Team objects and restart reports, 27 December 2026

Build `jam team_objects_test` for the
[semaphore](https://github.com/airos-works/haiku/issues/711) and
[port](https://github.com/airos-works/haiku/issues/712) checks.
Run it in a fresh process. It verifies order, independent cookies, deletion,
closed ports, ownership transfers and team exit. With `--bench` it also
checks every returned ID while timing ten complete listings per size.

| Objects | Semaphores before | After | Ports before | After |
|---:|---:|---:|---:|---:|
| 256 | 3.56 ms | 1.81 ms | 4.18 ms | 1.91 ms |
| 512 | 9.64 ms | 2.98 ms | 15.23 ms | 3.33 ms |
| 1,024 | 43.28 ms | 6.49 ms | 73.37 ms | 6.57 ms |
| 2,048 | 163.60 ms | 12.19 ms | 391.49 ms | 13.93 ms |

These are medians of three batches on the x86-64 KVM setup above, in
A/B/B/A/A/B order, comparing the listing paths from `563eef16c6` and
`e84c693a4a`. Each list lock protects four recent positions. The cookie
still counts entries from the start. Removal, transfer or port closure
invalidates positions for the affected owner. Frequent changes or competing
readers can still force scans from the head. A separate run completed
114,898 checks of both lists during 70,000 create/delete cycles.

A separate pair of instrumented kernels timed the semaphore lookup from
just after disabling interrupts through release of the locks. For 18 full
passes over 2,048 entries (36,882 calls per kernel including the end of
each list), the 99th percentile fell from 18 to 1 µs. The guest clock has
microsecond resolution. Physical interrupt delivery was outside the test.

For a throughput check, both guests used the same host CPU set. A child
listed its parent's 2,048 objects of each kind ten times a second and
cycled through 40,000 semaphore create/acquire/release/delete operations
per second. Median unrelated port write/read throughput over six runs
was 1.29 vs 1.28 million pairs/s. At unrestricted rates the semaphore
worker rose from 56,000 to 488,000 cycles/s while port throughput fell
from 984,000 to 876,000 pairs/s. With only port enumeration and traffic,
both unrestricted, throughput was 1.01 vs 1.00 million pairs/s.

### Restart watchdog

The [restart report](https://github.com/airos-works/haiku/issues/713)
visits live threads independently of the team list so it can still show
threads during team teardown. A temporary guest trigger called the report
writer directly. In the initial x86-64 run the debugger walker faulted on
a user frame with interrupts disabled. Both timed builds therefore used
the kernel-only live stack walk from `5ae7af21b3`.

After 200,000 additional thread exits, preparing the report for about 150
live threads took 23.8 vs 12.0 ms (median of five). All 12 suspended
markers and the reporting thread appeared in each of five further reports
during concurrent exits. With 3,000 suspended threads, the 256 KiB buffer
filled at 262,143 bytes and preparation took 453 vs 23 ms in one run.
These measurements end before opening the file. The normal lead time is
15 seconds. Disk latency and a physical watchdog reset remain untested.

The production kernels passed `team_objects_test`, `kernel_scaling_test`
and `select_wakeup_test` in x86-64 KVM and ARM64 QEMU (TCG).

## Allocator scaling and memory return, 27 December 2026

An X399 (Threadripper 1950X) and an X12 (Core i7-1180G7) used private
libroot builds in individual processes. The benchmark checked the loaded
library path. Both libraries used the same GCC 13.3 and Jam optimization
settings, including mimalloc's existing local flags. The control used
the OpenBSD allocator. The candidate set
`HAIKU_LIBROOT_MALLOC = mimalloc` in a separate output directory. Strict mode set
`MIMALLOC_HAIKU_OVERCOMMIT=0`. Immediate mode set
`MIMALLOC_PURGE_DELAY=0` with overcommit enabled.

### Mixed allocation and free

Rates are millions of operations per second in `kperf malloc N`.
Each worker replaces a randomly chosen one of 256 live allocations per
operation, touching up to 256 bytes. About 1% are large allocations.
Each invocation reports the best of three one-second rounds. One
invocation per allocator used one thread, then another used four.
The reverse order used eight threads then four. Both four-thread
results are shown to expose run-to-run variation.

| Machine | Allocator | 1 thread | 4 threads, first | 4 threads, second | 8 threads |
| --- | --- | ---: | ---: | ---: | ---: |
| X399 | OpenBSD | 4.83 | 2.62 | 3.19 | 2.30 |
| X399 | mimalloc strict | 3.60 | 22.24 | 24.19 | 72.99 |
| X399 | mimalloc | 14.64 | 31.69 | 30.19 | 86.19 |
| X399 | mimalloc immediate | 11.62 | 5.97 | 6.32 | 6.43 |
| X12 | OpenBSD | 6.66 | 6.00 | 5.57 | 5.48 |
| X12 | mimalloc strict | 5.32 | 28.08 | 24.29 | 70.88 |
| X12 | mimalloc | 18.65 | 43.39 | 43.06 | 80.30 |
| X12 | mimalloc immediate | 15.48 | 14.78 | 14.98 | 11.93 |

The ratios of four-thread medians were 10.65× and 7.47× for mimalloc
versus OpenBSD on X399 and X12 respectively. Strict mode achieved
7.99× and 4.52× but lost single-thread throughput. Immediate purging
reduced the gains to 2.12× and 2.57×. The one- and eight-thread results
are screening measurements. Application-level testing and repeated runs
are needed before choosing an allocator.

### Memory after a burst of allocations

Use `kperf retain 24 1` to fill 24 MiB in 1 KiB allocations, or
`kperf retain 128 256` for 128 MiB in 256 KiB allocations. A separate
process ran each case. Samples sum `ram_size` over its areas, including
the slot array and library mappings. The program frees all blocks,
waits 1.6 s and then allocates, touches and frees a 1 MiB block. The
table shows resident MiB at the end of the wait and after that last
allocation. The hardware driver used the same operations with a loaded
library check and an extra allocation timer.

| Allocator | X399 24 MiB | X12 24 MiB | X399 128 MiB | X12 128 MiB |
| --- | ---: | ---: | ---: | ---: |
| OpenBSD | 1.22 / 1.25 | 1.21 / 1.23 | 0.73 / 0.53 | 0.73 / 0.50 |
| mimalloc strict | 24.81 / 0.45 | 24.81 / 0.45 | 8.32 / 0.82 | 8.32 / 0.82 |
| mimalloc | 24.81 / 0.45 | 24.82 / 0.45 | 8.33 / 0.83 | 8.32 / 0.82 |
| mimalloc immediate | 0.44 / 0.44 | 0.44 / 0.44 | 0.81 / 0.81 | 0.80 / 0.80 |

The [allocator notes](../../../src/system/libroot/posix/malloc/mimalloc/README.haiku)
explain why a later allocation can release memory. Overcommit also
changes the point at which memory exhaustion can cause failure. Check
low-memory behavior, fork cost, idle processes and desktop stability
before considering a change to the default.

### Purge thresholds in x86-64 KVM

A four-vCPU guest used private mimalloc libraries with overcommit and
the usual purge delay. Only the compile-time byte count
`MI_HAIKU_PURGE_PENDING_MAX` changed. All three builds ran the same
retention tests, including a 19 MiB burst to check the effect of a
size that is not a multiple of either smaller threshold.

| Threshold | Idle after 19 MiB | Idle after 24 MiB | Idle after 128 MiB | Median 4-thread Mops/s |
| --- | ---: | ---: | ---: | ---: |
| 32 MiB | 19.69 MiB | 24.82 MiB | 8.33 MiB | 7.28 |
| 8 MiB | 3.69 MiB | 0.81 MiB | 0.82 MiB | 7.55 |
| 4 MiB | 3.69 MiB | 0.81 MiB | 0.81 MiB | 7.43 |

The threshold counts scheduled frees. A purge can leave later frees
pending until another threshold crossing or allocation. The guest
ran four groups of `kperf malloc 4` in threshold order 32/8/4, 4/8/32,
32/4/8 and 8/4/32. The ranges overlap on this busy host. Repeat on the
physical machines with varied application workloads before picking a
threshold. No allocator configuration changed in the image.
