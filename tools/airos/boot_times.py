#!/usr/bin/env python3
# Distributed under the terms of the MIT License.
"""Summarize complete serial logs from boot_probe.cpp, one boot per file."""

import argparse
import math
import re
from pathlib import Path
from statistics import median


def read_boot(path, x86=False, elapsed=False):
    log = path.read_bytes()
    if any(event in log for event in (
            b"PANIC:", b"Welcome to Boot Loader Death Land",
            b"Welcome to Kernel Debugging Land",
            b"entered the debugger:", b"BOOT_PROBE failed")):
        raise ValueError("debugger entry or failed probe")

    events = {}
    for name, stamp, count in re.findall(
            rb"BOOT_PROBE (start|tracker|deskbar|ready|healthy) (\d+)(?: (\d+))?", log):
        if name in events:
            raise ValueError("duplicate probe event, expected one boot per log")
        if name in (b"tracker", b"deskbar") and (not count or int(count) <= 0):
            raise ValueError("missing application window")
        events[name] = int(stamp)

    if len(events) != 5:
        raise ValueError("incomplete probe")
    ready = events[b"ready"]
    names = list(events)
    if (names[0] != b"start" or names[-2:] != [b"ready", b"healthy"]
            or list(events.values()) != sorted(events.values())
            or events[b"healthy"] - ready < 3_000_000):
        raise ValueError("inconsistent probe times")

    if elapsed:
        # A host-side logger supplies these timestamps relative to VM launch.
        match = re.search(rb"^[ \t]*(\d+\.\d+)[ \t]+BOOT_PROBE ready ", log, re.M)
        if not match or not 0 < float(match[1]) < math.inf:
            raise ValueError("expected elapsed seconds before BOOT_PROBE ready")
        return float(match[1])

    # Only SMP resets the TSC at kernel entry on x86. Single-CPU guests
    # already include the time spent in the firmware and loader.
    if x86:
        cpus = re.findall(rb"scheduler_init: found (\d+) logical cpus?\b", log)
        if len(cpus) != 1 or int(cpus[0]) < 1:
            raise ValueError("expected one x86 scheduler CPU count")
        times = re.findall(rb"boot: firmware (\d+) ms, boot loader (\d+) ms "
                           rb"before the kernel", log)
        if len(times) != 1:
            raise ValueError("expected one x86 firmware and boot loader timing")
        if int(cpus[0]) > 1:
            ready += sum(map(int, times[0])) * 1000
    return ready / 1_000_000


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    clocks = parser.add_mutually_exclusive_group()
    clocks.add_argument("--x86", action="store_true",
                        help="include x86 firmware and loader time using the "
                             "logged CPU count")
    clocks.add_argument("--elapsed", action="store_true",
                        help="use host elapsed seconds prefixed to each serial line")
    parser.add_argument("logs", type=Path, nargs="+")
    parser.add_argument("--compare", type=Path, nargs="+", metavar="LOG",
                        help="candidate logs in the same pair order")
    parser.add_argument("--check", action="store_true",
                        help="fail if either the median time or the median "
                             "paired change shows a slowdown")
    args = parser.parse_args()
    if args.check and not args.compare:
        parser.error("--check requires --compare")
    if args.compare and len(args.logs) != len(args.compare):
        parser.error("each baseline log needs a corresponding candidate log")

    def times(paths):
        result = []
        for path in paths:
            try:
                result.append(read_boot(path, args.x86, args.elapsed))
            except (OSError, ValueError) as error:
                parser.error(f"{path}: {error}")
        return result

    before = times(args.logs)
    after = times(args.compare) if args.compare else None
    clock = "x86 including firmware and loader" if args.x86 else "guest uptime"
    if args.elapsed:
        clock = "elapsed since VM launch"
    unit = "sample" if len(before) == 1 else "samples"
    print(f"Desktop ready ({clock}), {len(before)} {unit} per image")
    print(f"Median {median(before):.3f} s")
    if after:
        saved = [a - b for a, b in zip(before, after)]
        faster = sum(delta > 0 for delta in saved)
        print(f"Candidate median {median(after):.3f} s")
        print(f"Median paired saving {median(saved):.3f} s, "
              f"faster in {faster}/{len(saved)} pairs")
        if args.check and (median(after) > median(before) or median(saved) < 0):
            parser.exit(1, "Boot time increased. Review the individual pairs.\n")


if __name__ == "__main__":
    main()
