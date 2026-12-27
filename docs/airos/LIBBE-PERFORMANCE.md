# Shared BMessage reads and BMallocIO buffers

On 27 December 2026 two x86-64 machines ran paired tests of private
`libbe.so` builds from `9cc2230a4c` with GCC 13.3 and `-O2`. No
installed system library was replaced. The X399 has a Threadripper 1950X
and ran hrev60207+4608. The X12 Detachable has a Core i7-1180G7
and ran hrev60207+4860. Each test compared consecutive builds, adding
only the change being measured. The results describe these operations,
not application or system throughput.

## Concurrent reads

The first variable-size item in a field always has offset zero. Its
reader can bypass the shared position hint. On an exact hit, other
readers can use the previously published offset without writing it back.
Edits still update the hint, even at index zero. This matters when an
edit moves the following items. A writer still needs external exclusion.

Readers shared one message with 16 strings under one name and another
string under a second name. Each reader checked 240,000 lookups.
The timer started at release of the workers and ended at the last
worker's finish. Values below are **median paired throughput ratios**,
with six pairs in AB, BA, BA, AB, AB, BA order. A is the original
library and B includes `c89080aa42`.

| Lookup | X399, 1 reader | X399, 8 readers | X12, 1 reader | X12, 8 readers |
| --- | ---: | ---: | ---: | ---: |
| First string | 1.19× | 14.57× | 1.20× | 5.38× |
| Eighth string repeatedly | 1.03× | 11.96× | 0.96× | 4.58× |
| Cycle through 16 items | 1.04× | 1.12× | 0.97× | 1.40× |
| Alternate two field names, index zero | 1.17× | 11.81× | 1.19× | 4.94× |

The largest effects require concurrent reads of the same object.
For eight readers of the first string, median aggregate throughput
rose from 28.7 to 408.3 million reads/s on the X399 and from 49.6
to 248.5 million reads/s on the X12. All six pairs improved on each.
Cycling through indices still writes the hint. Single-reader changes
on the X12 were mixed, including a 4% drop for the repeated eighth item.
An earlier X12 run with a VM active measured a smaller 2.54× gain for
eight readers of the first string. The table uses the quieter repeat.

## Buffer allocation

The next build adds `28a7f6998a`. A first allocation uses `calloc`,
allowing the allocator to supply zero pages on demand. Growing an
existing allocation still clears the added storage. Resizing within
the same rounded block avoids `realloc`.

For each 64 MiB buffer the sparse test wrote 64 bytes at the beginning
of each of 32 equal regions and then verified every byte. Resident
bytes are from the containing area's `ram_size` before that scan.
They do not measure reserved virtual space or system-wide memory.
The dense test allocated another buffer and filled it with 1 MiB
writes. Times are medians of six samples per build in the same paired
order as above.

| Operation | X399 before | X399 after | X12 before | X12 after |
| --- | ---: | ---: | ---: | ---: |
| Resident after sparse writes | 64 MiB | 2 MiB | 64 MiB | 1.95 MiB |
| Allocate, sparse writes and full scan | 38.03 ms | 36.18 ms | 29.42 ms | 29.26 ms |
| Allocate and fill all 64 MiB | 28.43 ms | 25.91 ms | 12.60 ms | 10.88 ms |
| 100,000 resizes in one block | 2.84 ms | 0.36 ms | 1.84 ms | 0.22 ms |

Scanning the entire allocation incurs the deferred page faults. The
large resident savings apply while most pages remain untouched.
Small allocations had mixed results. For example, filling 1 MiB took
0.32 vs 0.34 ms on the X399 and 0.24 vs 0.20 ms on the X12.

## Reusing the message header

The next comparison used the buffer build as control and added
`6a7cd93367`. Reset, assignment and native unflatten keep the 68-byte
header when one is present. They still release the previous payload
and handle pending replies. A fresh message also benefits because its
constructor already allocated a header.

Each run performed 240,000 operations. Except for the empty reset, the
message contained an integer and a string. After a warm-up per build,
both machines ran the same six pairs as the reader test. Every row
improved in all six pairs on each machine.

| Operation | X399 before / after (ms) | Paired speedup | X12 before / after (ms) | Paired speedup |
| --- | ---: | ---: | ---: | ---: |
| Reset an empty message | 20.04 / 5.24 | 3.79× | 11.80 / 2.68 | 4.39× |
| Reset and refill | 122.23 / 103.79 | 1.18× | 75.26 / 66.17 | 1.13× |
| Assign | 49.05 / 35.19 | 1.40× | 31.72 / 21.94 | 1.46× |
| Unflatten into an existing message | 65.33 / 51.02 | 1.29× | 41.41 / 31.51 | 1.31× |
| Construct, unflatten and destroy | 91.07 / 74.48 | 1.22× | 54.97 / 45.96 | 1.18× |

A separate test sent 12,000 synchronous requests to a second thread
in the same team. Each reply echoed an integer and a string. The test
checked every reply and reused the reply object. It also checked that
a waiting sender received `B_NO_REPLY` on destruction, reset, assignment
and unflatten when the handler did not reply explicitly.

| System | Median µs per round trip before / after | Paired throughput | Faster pairs |
| --- | ---: | ---: | ---: |
| X399 | 18.79 / 17.62 | 1.006× | 7/12 |
| X12 | 8.47 / 7.92 | 1.044× | 10/12 |
| x86-64 KVM | 41.21 / 44.28 | 0.921× | 2/6 |

The hardware tests used a warm-up per build, six pairs in the order
above and another six with the order reversed. KVM used the first
six pairs after warm-up on a busy build host. Delivery and scheduling
account for much of the time in this test. The X399 results varied
widely and KVM was slower. The isolated gains do not justify a general
claim about application latency.

## Repeating the tests

Build `jam -sOPTIM=-O2 libbe.so` for each revision in separate output
directories. Copy each library to a private directory on the target.
The [standalone benchmark](../../tools/airos/libbe_perf.cpp) combines the
measurement drivers used for the tables. Compile it once on Haiku
and use the same executable throughout.

```sh
g++ -std=c++17 -O2 libbe_perf.cpp -o libbe_perf -lbe
for build in A B B A B A A B A B B A
do
    echo "$build"
    LIBRARY_PATH="$PWD/$build:/boot/system/lib" ./libbe_perf || exit 1
done
```

Check the reported library path and final PASS each time. Use the
message build as the control for the buffer comparison. All times
are in microseconds. READ gives mode, readers, total calls and elapsed
time. SPARSE gives allocation size in bytes, resident bytes before and
after the small writes, then allocation, write and scan times. RESIZE
gives elapsed time. DENSE gives size in bytes and elapsed time.

For the header comparison, assign A to the buffer build and B to the
header build. Run the executable with `reuse` or `ping` to isolate
each series. REUSE gives the operation name, iterations and elapsed
microseconds. PING gives requests and elapsed microseconds. The
standalone driver adds explicit status checks to the original ping
probe. The first two runs (one per build) serve as warm-ups and are
excluded from the tables.

For correctness, build and run `message_item_access_test`,
`message_unflatten_test`, and `UnitTester MallocIOTest` with its
support test add-on. All passed in x86-64 QEMU, including 904,533
item checks and 16 buffer tests. ARM64 and RISC-V were build-checked.
