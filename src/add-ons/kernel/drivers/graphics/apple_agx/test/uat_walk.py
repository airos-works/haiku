# Copyright 2026, air/OS. All rights reserved.
# Distributed under the terms of the MIT License.
"""Walks page tables the driver's UatPageTable wrote (agx_test uat) with
m1n1's own decoding of the UAT's entries (proxyclient/m1n1/hw/uat.py, MIT:
the PTE and Page_PTE register layouts and their access tables), and
compares every page with what the test expected.

  python3 uat_walk.py <m1n1 proxyclient dir> <memory.bin> <expected file>

The expected file: "ttb <address> base <address of the image>", then one
line per mapping: "<GPU address> <physical address> <size> fw:<..>
gpu:<..>" (the firmware's access as m1n1 shows it for EL1, the GPU's).
"""

import os
import struct
import sys

sys.path.insert(0, sys.argv[1])
os.environ["AGX_FWVER"] = "V13_5"
os.environ["AGX_GPU"] = "G13"
from m1n1.hw.uat import PTE, Page_PTE, UAT  # noqa: E402

image = open(sys.argv[2], "rb").read()
lines = open(sys.argv[3]).read().split("\n")
header = lines[0].split()
ttb, base = int(header[1], 0), int(header[3], 0)


def read64(address):
	offset = address - base
	if offset < 0 or offset + 8 > len(image):
		raise Exception("table outside the image: %#x" % address)
	return struct.unpack("<Q", image[offset:offset + 8])[0]


def walk(va):
	"""m1n1's levels below the TTBR: L1 (bits 36..38), L2, L3."""
	table = ttb
	for off, size in ((UAT.L1_OFF, UAT.L1_SIZE), (UAT.L2_OFF, UAT.Lx_SIZE)):
		index = (va >> off) & (size - 1)
		pte = PTE(read64(table + 8 * index))
		if not pte.valid() or pte.block():
			return None
		table = pte.offset()
	index = (va >> UAT.L3_OFF) & (UAT.Lx_SIZE - 1)
	pte = Page_PTE(read64(table + 8 * index))
	return pte if pte.valid() else None


failures = 0
pages = 0
for line in lines[1:]:
	if not line.strip():
		continue
	va, pa, size, fw, gpu = line.split()
	va, pa, size = int(va, 0), int(pa, 0), int(size, 0)
	fw, gpu = fw.split(":")[1], gpu.split(":")[1]
	for offset in range(0, size, UAT.PAGE_SIZE):
		pages += 1
		pte = walk(va + offset)
		if pte is None:
			print("FAIL %#x: not mapped" % (va + offset))
			failures += 1
			continue
		got = (pte.offset(), pte.access_fw(0), pte.access_gpu())
		want = (pa + offset, fw, gpu)
		if got != want:
			print("FAIL %#x: %s, expected %s (%s)" % (va + offset, got, want,
				pte.describe()))
			failures += 1
print("uat walk (m1n1's decoding): %d pages, %s" % (pages,
	"FAILED" if failures else "passed"))
sys.exit(1 if failures else 0)
