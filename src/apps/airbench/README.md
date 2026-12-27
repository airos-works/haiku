# airBench

Open **Deskbar → Utilities → airBench** on a regular air/OS image and choose
**Run benchmarks**. The first complete run in that window scores 100.
**Run again** shows the speed change for each workload. **Save results…**
writes the most recent complete run, including its raw samples, to JSON.

The same engine runs in Terminal or a headless session.

```sh
airbench --list
airbench --quick
airbench --test parallel --threads 4
airbench --json > baseline.json
```

To compare across reboots, save a second run as `candidate.json`. From the
[airos-ci](https://github.com/airos-works/airos-ci) checkout, run

```sh
python3 images/airbench.py compare baseline.json candidate.json -o report.html
```

Open the HTML file locally. No service or upload is required.

## What the numbers measure

Each workload warms up once. The standard profile takes seven samples of
at least 125 ms each. Quick takes five of at least 15 ms. Samples contain
whole batches and use elapsed monotonic time, including scheduling delays.
The median is the middle sample. MAD is the median absolute distance from
that median, shown in the interface as a percentage of the median.

| Workloads | Scope |
| --- | --- |
| render, parallel | Same 512 × 384 fractal. Parallel includes thread startup and joining, using up to 32 logical CPUs by default. |
| sort | Copy and sort 32,768 deterministic 32-bit keys. |
| copy, chase | Repeated 8 MiB copies and dependent reads around a randomized 8 MiB cycle. Caches affect both. |
| port, select, thread | Same-thread Haiku port round trips, polling a writable pipe and starting and joining an empty thread. |
| blend, readback | CPU rendering loops compiled from app_server sources. These exclude GPU and display latency. |
| stat, read, write | Metadata for libroot and cached reads or buffered writes of a temporary 1 MiB file under /tmp. The file is unlinked on creation. These do not measure durable disk throughput. |
| launch | Load, start and wait for a shell to exit. This includes runtime loader costs. |

The index weights each workload equally. It is 100 times the geometric
mean of candidate/reference throughput and reference/candidate latency.
A positive speed change means faster work. A 20% reduction in latency
corresponds to a 25% speed increase.

## Comparing compiler settings

Use the same physical machine, power settings, boot medium and idle time.
Record the two image manifests, exact flags and whether the benchmark
itself was rebuilt. For kernel-only comparisons, keep the same userland
and airBench binary. For a whole-image comparison, rebuild both images
cleanly with the same compiler. Alternate baseline and candidate boots
several times, check the affected workloads and repeat on each CPU class.
Compare variation between boots as well as within runs. VM smoke runs can
flag changes for investigation, but host contention can dominate timings.

`uptime_s` is kernel uptime at measurement start. CI waits for input_server
before starting. This includes any scheduling delay and is only a proxy
for desktop readiness. `used_mib` is system-wide memory in use at startup.
The exported compiler version is the one that built airBench.

Increment the JSON schema when changing workloads, units or timing in a way
that makes old samples incomparable. Keep the airos-ci reader in sync.
