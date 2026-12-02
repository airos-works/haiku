#!/usr/bin/env python3
# Copyright 2026, air/OS. All rights reserved.
# Distributed under the terms of the MIT License.
"""Compares firmware structures field by field, by agx_fw_13_5.h's layout.

What the Linux driver sent (raw bytes of a work item, as m1n1's hypervisor
tracer saved them with tools/pi/trace_agx_light.py) against what air/OS'
driver built (agx_tool replay ... dump <file>):

  fwcompare.py <struct> <linux.bin> <dump file> <name in the dump>
  fwcompare.py fields <struct>          # the flattened layout

Every field (nested structures flattened) whose bytes differ is printed.
GPU addresses differ between two drivers by nature: a field whose two
values are both addresses (of the kernel half, 0xffffffa..., or of a
user VM's driver range) is printed as "address" and not counted.
"""

import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import layout


def flat_fields(name, structs, compiled, prefix="", base=0):
	size, fields = compiled[name]
	out = []
	types = dict((f, t) for f, t, _ in dict(structs)[name])
	for field, (offset, fsize, is_array) in sorted(fields.items(),
			key=lambda kv: kv[1][0]):
		t = types.get(field, "").strip()
		if t in compiled and not is_array and t not in ("agx_u32", "agx_u64"):
			out += flat_fields(t, structs, compiled, prefix + field + ".",
				base + offset)
		else:
			out.append((prefix + field, base + offset, fsize))
	# a union's or a nested structure's own entry goes when its members are
	# there
	names = set(f for f, _, _ in out)
	return [e for e in out if not any(n.startswith(e[0] + ".") for n in names)]


def is_address(v):
	return (v >> 40) == 0xffffff or 0x7000000000 <= v < 0x8000000000


def read_dump(path, name):
	data = open(path, "rb").read()
	off = 0
	while off + 32 <= len(data):
		n = data[off:off + 16].split(b"\0")[0].decode()
		gpu, size = struct.unpack_from("<QI", data, off + 16)
		if n == name:
			return data[off + 32: off + 32 + size], gpu
		off += 32 + size
	raise SystemExit(f"{name} not in {path}")


def main():
	structs = layout.header_structs()
	compiled = layout.compiled_layout(structs)
	if sys.argv[1] == "fields":
		for f, o, s in flat_fields(sys.argv[2], structs, compiled):
			print(f"{o:#06x} {s:4d} {f}")
		return
	name, linux_path, dump_path, dump_name = sys.argv[1:5]
	ours, ours_gpu = read_dump(dump_path, dump_name)
	theirs = open(linux_path, "rb").read()
	size = compiled[name][0]
	differ = addresses = 0
	for f, o, s in flat_fields(name, structs, compiled):
		a, b = theirs[o:o + s], ours[o:o + s]
		if a == b:
			continue
		if s in (4, 8):
			va = int.from_bytes(a, "little")
			vb = int.from_bytes(b, "little")
			strip = (1 << 52) - 1
			if s == 8 and (is_address(va) or is_address(va & strip)) \
					and (is_address(vb) or is_address(vb & strip)):
				addresses += 1
				print(f"  address {o:#06x} {f}: {va:#x} / {vb:#x}")
				continue
			print(f"DIFFERS  {o:#06x} {f}: Linux {va:#x}, air/OS {vb:#x}")
		else:
			print(f"DIFFERS  {o:#06x} {f} ({s} bytes): Linux {a.hex()}, "
				f"air/OS {b.hex()}")
		differ += 1
	print(f"{name}: {size} bytes, {differ} fields differ, {addresses} "
		"addresses")


if __name__ == "__main__":
	main()
