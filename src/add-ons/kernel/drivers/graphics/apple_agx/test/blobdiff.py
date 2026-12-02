# Copyright 2026, air/OS. All rights reserved.
# Distributed under the terms of the MIT License.
"""Compares the driver's HwDataA, HwDataB and Globals with m1n1's (the blobs
m1n1 leaves in reserved memory, as the probe saved them) and names every
field that differs. Differences in EXPLAINED pass; anything else fails.

  python3 blobdiff.py <unused> <driver's blob dir> <m1n1's blob dir>

The driver's: hwdata_a.bin, hwdata_b.bin, globals.bin (agx_test blobs or
the probe); m1n1's: m1n1-hwdata_a.bin, m1n1-hwdata_b.bin, m1n1-globals.bin.
"""

import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import layout  # noqa: E402

# Fields that differ for a known reason. m1n1 takes the base P-state from
# Apple's device tree ("gpu-perf-base-pstate", 1 when it is missing, as on
# the iMac), the Linux driver and this one from the Linux device tree's
# "apple,perf-base-pstate" (3): everything computed from it differs. The
# probe also builds the blobs with m1n1's base P-state to show that nothing
# else does.
EXPLAINED = {
	"HwDataA": {"base_pstate_scaled", "base_pstate_scaled_2",
		"base_pstate_scaled_3", "base_pstate_scaled_4", "boost_state_unk_k"},
	"HwDataB": {"rel_boost_freqs"},
	"Globals": set(),
}

FILES = (("HwDataA", "hwdata_a.bin"), ("HwDataB", "hwdata_b.bin"),
	("Globals", "globals.bin"))


def main():
	ours_dir, theirs_dir = sys.argv[2], sys.argv[3]
	structs = layout.header_structs()
	compiled = layout.compiled_layout(structs)
	failed = False
	for sname, name in FILES:
		ours = open(os.path.join(ours_dir, name), "rb").read()
		theirs = open(os.path.join(theirs_dir, "m1n1-" + name), "rb").read()
		size, fields = compiled[sname]
		if len(theirs) < size:
			print("%s: m1n1's is %d bytes, ours %d" % (sname, len(theirs),
				size))
			failed = True
			continue
		theirs = theirs[:size]
		# the innermost field of each byte
		owner = [None] * size
		for f, (off, fsize, arr) in sorted(fields.items(),
				key=lambda i: -i[1][1]):
			for i in range(off, min(off + fsize, size)):
				owner[i] = f
		differing = {}
		for i in range(size):
			if ours[i] != theirs[i]:
				differing.setdefault(owner[i] or "?", []).append(i)
		unexplained = [f for f in differing
			if f.split(".")[-1] not in EXPLAINED[sname]]
		if not differing:
			print("%s: equal to m1n1's (%d bytes)" % (sname, size))
		for f, offsets in sorted(differing.items(), key=lambda i: i[1][0]):
			off = fields[f][0] if f in fields else offsets[0]
			fsize = fields[f][1] if f in fields else 4
			mark = "explained" if f not in unexplained else "UNEXPLAINED"
			if fsize in (4, 8) and not fields.get(f, (0, 0, True))[2]:
				fmt = "<I" if fsize == 4 else "<Q"
				print("%s.%s at %#x: ours %#x, m1n1's %#x (%s)" % (sname, f,
					off, struct.unpack_from(fmt, ours, off)[0],
					struct.unpack_from(fmt, theirs, off)[0], mark))
			else:
				print("%s.%s at %#x: %d bytes differ, first at %#x (%s)" % (
					sname, f, off, len(offsets), offsets[0], mark))
		if unexplained:
			failed = True
	print("blob comparison with m1n1: %s" % ("FAILED" if failed else "passed"))
	return 1 if failed else 0


if __name__ == "__main__":
	sys.exit(main())
