#!/usr/bin/env python3
# Turns a trace of m1n1's proxyclient/hv/trace_atc.py (Linux, or anything else,
# bringing up a Type-C PHY under m1n1's hypervisor) into the form atcphy_test
# prints: "W <block> <offset> <value>" for every write, in order, and with
# --seed the first value seen of every register ("S <block> <offset> <value>"),
# which the test's register file starts from.
#
#   atcphy_trace.py <m1n1 tree> <trace> [--from <line>] [--seed]
#   atcphy_trace.py --traced < <write list>   (only what the tracer sees)
#
# Register names are resolved through m1n1's own register maps (atc.py,
# dwc3.py); only the PHY's blocks are kept (core, usb2phy, pipehandler), the
# DWC3 core's registers and the DisplayPort AUX channel's are dropped.
import re, sys

if "--traced" in sys.argv:
	# keep the writes of a write list (stdin) to what trace_atc.py traces:
	# not the fabric's lists at 0x45000, not the bus bridge (axi2af)
	for line in sys.stdin:
		kind, block, offset, value = line.split()
		offset = int(offset, 16)
		if block in ("usb2phy", "pipehandler") or (block == "core" and (
				offset < 0x6a00 or 0x7000 <= offset < 0x18000
				or 0x20000 <= offset < 0x24000)):
			sys.stdout.write(line)
	sys.exit(0)

m1n1, trace = (sys.argv + ["", ""])[1:3]
start = int(sys.argv[sys.argv.index("--from") + 1]) if "--from" in sys.argv else 0
seed = "--seed" in sys.argv


def regmap(path, cls):
	names, arrays = {}, {}
	inside = False
	for line in open(path):
		if line.startswith("class "):
			inside = line.startswith("class %s(" % cls)
			continue
		if not inside:
			continue
		m = re.match(r"\s+(\w+)\s*=\s*irange\((0x[0-9a-fA-F]+)", line)
		if m:
			arrays[m.group(1)] = int(m.group(2), 16)
			continue
		m = re.match(r"\s+(\w+)\s*=\s*(0x[0-9a-fA-F]+)\s*,", line)
		if m:
			names[m.group(1)] = int(m.group(2), 16)
	return names, arrays


hw = m1n1 + "/proxyclient/m1n1/hw/"
core, coreArrays = regmap(hw + "atc.py", "AtcPhyRegs")
usb2, _ = regmap(hw + "atc.py", "Usb2PhyRegs")
pipe, _ = regmap(hw + "dwc3.py", "PipehandlerRegs")

seen = {}
out = []
pattern = re.compile(r"\[(PhyTracer|Dwc3Tracer)[^]]*\] MMIO: ([RW])\.4\s+(\S+) = (0x[0-9a-f]+)")
for number, line in enumerate(open(trace, errors="replace"), 1):
	if number < start:
		continue
	m = pattern.search(line)
	if not m:
		continue
	tracer, kind, name, value = m.groups()
	value = int(value, 16)
	block = offset = None
	if tracer == "PhyTracer":
		if name in usb2:
			block, offset = "usb2phy", usb2[name]
		elif name in core:
			block, offset = "core", core[name]
		else:
			a = re.match(r"(\w+)\[(\d+)\]$", name)
			if a and a.group(1) in coreArrays:
				block, offset = "core", coreArrays[a.group(1)] + 4 * int(a.group(2))
	elif name in pipe:
		block, offset = "pipehandler", pipe[name]
	if block is None:
		continue
	# the DisplayPort AUX channel and its clocks: not set up for USB 3
	if block == "core" and (offset >= 0x50000 or offset in (0x7000, 0x1028)):
		continue
	key = (block, offset)
	if key not in seen:
		seen[key] = value
	if kind == "W":
		out.append("W %s %#x %#x" % (block, offset, value))

if seed:
	for (block, offset), value in sorted(seen.items()):
		print("S %s %#x %#x" % (block, offset, value))
else:
	print("\n".join(out))
