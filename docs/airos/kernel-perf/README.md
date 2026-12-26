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

Follow-ups cover [semaphores](https://github.com/airos-works/haiku/issues/711),
[ports](https://github.com/airos-works/haiku/issues/712) and the
[restart watchdog](https://github.com/airos-works/haiku/issues/713).
