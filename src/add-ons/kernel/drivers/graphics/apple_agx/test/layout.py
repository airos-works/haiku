#!/usr/bin/env python3
# Copyright 2026, air/OS. All rights reserved.
# Distributed under the terms of the MIT License.
"""Checks agx_fw_13_5.h against m1n1's Python model of the same firmware.

The header's layout as the build host's compiler makes it (a small program
prints every field's offset and size) is compared with what m1n1's model
says for firmware 13.5 on a G13 (Ver V13_5, G13): every structure's size,
and for every field of the model a field of the header that starts at the
same offset (or an array of the header that covers it). Fields with the
same name (or a name in ALIASES) must be at the same offset.

usage:
  layout.py check   <m1n1 proxyclient dir | table file>
  layout.py table   <m1n1 proxyclient dir>      # the model's layout, saved
                                                # as test/m1n1-13.5-g13.txt
  layout.py offsets <m1n1 proxyclient dir | table file>
                                                # writes agx_fw_offsets_13_5.h

Needs c++ and, to read the model itself, Python with "construct" (m1n1's
requirement): the lab's venv has it.
"""

import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
DRIVER = os.path.dirname(HERE)
HEADER = os.path.join(DRIVER, "agx_fw_13_5.h")
OFFSETS = os.path.join(DRIVER, "agx_fw_offsets_13_5.h")
TABLE = os.path.join(HERE, "m1n1-13.5-g13.txt")

# header structure -> m1n1 class (proxyclient/m1n1/fw/agx/*.py)
STRUCTS = {
	"FwStatus": "InitData_FWStatus",
	"HwDataShared1": "AGXHWDataShared1",
	"HwDataShared2Curve": "AGXHWDataShared2Curve",
	"HwDataShared2": "AGXHWDataShared2",
	"HwDataShared3": "AGXHWDataShared3",
	"HwDataA130Extra": "AGXHWDataA130Extra",
	"T81xxData": "AGXHWDataT81xx",
	"PowerZone": "PowerZone",
	"HwDataA": "AGXHWDataA",
	"IOMapping": "IOMapping",
	"HwDataB": "AGXHWDataB",
	"GpuGlobalStatsVtx": "InitData_GPUGlobalStatsTA",
	"GpuGlobalStatsFrag": "InitData_GPUGlobalStats3D",
	"RuntimePointers": "InitData_RegionB",
	"PendingStamp": "InitData_PendingStamp",
	"FaultInfo": "InitData_FaultInfo",
	"PowerZoneGlobal": "RCPowerZone",
	"Globals": "InitData_RegionC",
	"UatLevelInfo": "UatLevelInfo",
	"InitData": "InitData",
	"FwCtlMsg": "FWCtlMsg",
	"RawFwLogPayloadMsg": "FWLogMsg",
	"RawKTraceMsg": "KTraceMsg",
	"PipeMsg": "RunCmdQueueMsg",
	"DeviceControlMsg": "DC_Init",
	"EventMsg": "FaultMsg",
	"StatsMsg": "StatsMsg_PowerOn",
}

# The work submission's structures (fw/event.rs, job.rs, workqueue.rs,
# buffer.rs, vertex.rs, fragment.rs, microseq.rs). m1n1's model of them has
# not followed the firmware as the Rust driver has: it differs in sizes and
# in places (RunVertex 1564 against 1544 bytes, RunFragment 2420 against
# 2412, QueueInfo, the microsequence's ops). What Linux sends to this very
# firmware decides: fwcompare.py compares the driver's structures with the
# Linux driver's, traced on the Mac (LAB.md "The GPU"), and they matched.
# The model's view is printed, not counted.
WORK_STRUCTS = {
	"LinkedListHead": "LinkedListHead",
	"Notifier": "EventControl",
	"JobMeta": "JobMeta",
	"EncoderParams": "EncoderParams",
	"TimestampPointers": "TimeStampPointers",
	"Barrier": "WorkCommandBarrier",
	"GpuContextData": "GPUContextData",
	"RingState": "CommandQueuePointers",
	"QueueInfo": "CommandQueueInfo",
	"BufferBlockControl": "BufferManagerBlockControl",
	"BufferCounter": "BufferManagerCounter",
	"BufferStats": "BufferManagerMisc",
	"BufferInfo": "BufferManagerInfo",
	"Scene": "BufferThing",
	"InitBuffer": "WorkCommandInitBM",
	"TilingParameters": "TilingParameters",
	"VertexJobParameters1": "StartTACmdStruct2",
	"RunVertex": "WorkCommandTA",
	"AuxFBInfo": "AuxFBInfo",
	"FragmentJobParameters1": "Start3DStruct2",
	"FragmentJobParameters2": "Start3DStruct1",
	"FragmentJobParameters3": "Start3DStruct3",
	"RunFragment": "WorkCommand3D",
	"Attachment": "Attachment",
	"TimestampOp": "TimestampCmd",
	"StartVertex": "StartTACmd",
	"FinalizeVertex": "FinalizeTACmd",
	"StartFragment": "Start3DCmd",
	"FinalizeFragment": "Finalize3DCmd",
}

# (header structure, header field) -> m1n1 field, where the names differ
ALIASES = {
	("InitData", "unk_buf"): "regionA_addr",
	("InitData", "runtime_pointers"): "regionB_addr",
	("InitData", "globals"): "regionC_addr",
	("InitData", "fw_status"): "fw_status_addr",
	("InitData", "__pad0"): "pad_8c",
	("RuntimePointers", "stats_vtx"): "stats_ta_addr",
	("RuntimePointers", "stats_frag"): "stats_3d_addr",
	("RuntimePointers", "stats_comp"): "stats_cp_addr",
	("RuntimePointers", "hwdata_a"): "hwdata_a_addr",
	("RuntimePointers", "unkptr_190"): "fault_info_addr",
	("RuntimePointers", "hwdata_b"): "hwdata_b_addr",
	("RuntimePointers", "hwdata_b_2"): "hwdata_b_addr2",
	("RuntimePointers", "fwlog_buf"): "fwlog_ring2",
	("PipeMsg", "pipe_type"): "queue_type",
	("PipeMsg", "work_queue"): "cmdqueue_addr",
	("PipeMsg", "wptr"): "head",
	("PipeMsg", "event_slot"): "event_number",
	("PipeMsg", "is_new"): "new_queue",
	("DeviceControlMsg", "type"): "msg_type",
	("EventMsg", "type"): "msg_type",
	("StatsMsg", "type"): "msg_type",
	("FwStatus", "fwctl_channel"): "fwctl_channel",
}

# fields whose size differs from the model's on purpose
SIZE_OK = {
	# the Rust driver reads the halt count as 64 bits, m1n1 as 32 (the
	# next 4 bytes are padding in both)
	("FwStatus", "flags.halt_count"),
	# a bool and padding in the Rust driver, 32 bits in m1n1: the same
	# bytes for 0 and 1
	("PipeMsg", "is_new"),
}

# structures the Rust driver makes larger than the firmware's on purpose
# ("This changes all the time and we don't use it, let's just make it a big
# buffer"): the firmware's must fit
LARGER = {"GpuGlobalStatsVtx", "GpuGlobalStatsFrag"}

# where the two references disagree, and why it does not matter here
KNOWN = {
	# 13.0's new word: the Rust driver has it before unk_534, m1n1's
	# Python model after unk_538 (unk_53c_0); both are 0 on the T8103
	("HwDataB", "unk_534"), ("HwDataB", "unk_538"),
}


def model_layout(source):
	"""{class: (size, [(field, offset, size)])} from m1n1 or a saved table."""
	if os.path.isdir(source):
		script = os.path.join(HERE, "m1n1_layout.py")
		text = subprocess.run([sys.executable, "-I", script, source],
			check=True, capture_output=True, text=True).stdout
	else:
		text = open(source).read()
	layout, current = {}, None
	for line in text.splitlines():
		if not line.strip() or line.startswith("#"):
			continue
		if line.startswith("  "):
			name, off, size = line.split()
			layout[current][1].append((name, int(off), int(size)))
		else:
			current, size = line.split()
			layout[current] = (int(size), [])
	return layout, text


def header_structs():
	"""[(struct, [(field, type, is_array)])] of the header, in order; the
	members of an anonymous union count as fields."""
	text = open(HEADER).read()
	text = re.sub(r"//[^\n]*", "", text)
	result = []
	for m in re.finditer(r"\nstruct (\w+) \{\n(.*?)\n\}", text, re.S):
		name, body = m.group(1), m.group(2)
		fields = []
		depth = 0
		for line in body.splitlines():
			line = line.strip()
			if line.startswith("union") or line.startswith("struct {"):
				depth += 1
				continue
			if line.startswith("}"):
				depth -= 1
				continue
			if depth > 1 or not line.endswith(";"):
				continue
			fm = re.match(r"^([\w ]+?)\s+(\w+)((\[[^\]]+\])*);$", line)
			if fm:
				fields.append((fm.group(2), fm.group(1), bool(fm.group(3))))
		result.append((name, fields))
	return result


def compiled_layout(structs):
	"""{struct: (size, {field: (offset, size, is_array)})} by the compiler."""
	with tempfile.TemporaryDirectory() as work:
		source = os.path.join(work, "dump.cpp")
		with open(source, "w") as f:
			f.write("#define AGX_NO_OFFSET_CHECKS\n")
			f.write('#include "agx_fw_13_5.h"\n#include <stdio.h>\n'
				"#include <stddef.h>\nusing namespace agx;\n"
				"int main() {\n")
			for name, fields in structs:
				f.write('printf("S %s %%zu\\n", sizeof(%s));\n' % (name, name))
				for field, ftype, is_array in fields:
					f.write('printf("F %s %s %%zu %%zu %d\\n", '
						"offsetof(%s, %s), sizeof(((%s*)0)->%s));\n"
						% (name, field, int(is_array), name, field, name, field))
			f.write("return 0;\n}\n")
		binary = os.path.join(work, "dump")
		subprocess.run(["c++", "-std=c++17", "-Wno-invalid-offsetof",
			"-I", DRIVER, "-I", os.path.join(HERE, "host"), "-o", binary,
			source], check=True)
		text = subprocess.run([binary], check=True, capture_output=True,
			text=True).stdout
	result = {}
	for line in text.splitlines():
		parts = line.split()
		if parts[0] == "S":
			result[parts[1]] = (int(parts[2]), {})
		else:
			result[parts[1]][1][parts[2]] = (int(parts[3]), int(parts[4]),
				parts[5] == "1")
	# fields of nested structures, at their offsets in the outer one
	types = {name: {f: t for f, t, a in fields} for name, fields in structs}

	def flatten(name):
		size, fields = result[name]
		flat = {}
		for f, (off, fsize, arr) in fields.items():
			t = types[name][f]
			if not arr and t in result and t != name:
				flat[f] = (off, fsize, True)
				for nf, (noff, nsize, narr) in flatten(t).items():
					flat[f + "." + nf] = (off + noff, nsize, narr)
			else:
				flat[f] = (off, fsize, arr)
		return flat
	return {name: (result[name][0], flatten(name)) for name in result}


def check(source):
	model, _ = model_layout(source)
	header = compiled_layout(header_structs())
	errors, checked, covered, named = [], 0, 0, 0
	strict = None
	for struct, cls in list(STRUCTS.items()) + list(WORK_STRUCTS.items()):
		if struct not in STRUCTS and strict is None:
			strict = len(errors)
		size, fields = header[struct]
		msize, mfields = model[cls]
		if size != msize and not (struct in LARGER and size > msize):
			errors.append("%s: %d bytes, m1n1's %s %d" % (struct, size, cls,
				msize))
		starts = {}
		for f, (off, fsize, arr) in fields.items():
			starts.setdefault(off, []).append((f, fsize, arr))
		by_name = {f: (off, fsize) for f, off, fsize in mfields}
		for f, (off, fsize, arr) in fields.items():
			mname = ALIASES.get((struct, f), f)
			if (struct, f) in KNOWN:
				continue
			if "." in mname:
				# a field of a nested structure: m1n1 has most of them
				# flat, under the same name
				last = mname.split(".")[-1]
				if last in by_name and by_name[last][0] == off:
					named += 1
				continue
			if mname in by_name:
				named += 1
				if by_name[mname][0] != off and arr and re.match(
						r"^_*(unk|pad)", f.split(".")[-1]):
					# both unknown blobs: m1n1 and the Rust driver name
					# them after different offsets
					continue
				if by_name[mname][0] != off:
					errors.append("%s.%s at %#x, m1n1's %s.%s at %#x"
						% (struct, f, off, cls, mname, by_name[mname][0]))
		for mf, moff, msz in mfields:
			if msz <= 0:
				continue
			checked += 1
			if moff in starts:
				here = starts[moff]
				if not any(fsize == msz or arr or (struct, f) in SIZE_OK
						for f, fsize, arr in here) and moff + msz <= size:
					# a scalar of another size where the model has one
					f, fsize, arr = here[0]
					errors.append("%s.%s (%d bytes) at %#x: m1n1's %s.%s has "
						"%d bytes" % (struct, f, fsize, moff, cls, mf, msz))
				continue
			# inside an array of the header, or a run of them?
			pos, inside = moff, True
			while pos < moff + msz:
				run = [(off, fsize) for f, (off, fsize, arr) in fields.items()
					if arr and off <= pos < off + fsize]
				if not run:
					inside = False
					break
				pos = run[0][0] + run[0][1]
			if inside:
				covered += 1
				continue
			errors.append("%s: nothing starts at %#x (m1n1's %s.%s, %d bytes)"
				% (struct, moff, cls, mf, msz))
	for e in errors[:strict]:
		print("MISMATCH", e)
	if "-v" in sys.argv:
		for e in errors[strict:]:
			print("model differs:", e)
	print("%d structures compared with m1n1's model: %d of its field offsets "
		"found (%d inside arrays of the header), %d fields by name; %d "
		"mismatches; %d work submission structures, where the model differs "
		"in %d places (the Linux trace decides there: fwcompare.py)"
		% (len(STRUCTS), checked - len(errors), covered, named, strict,
			len(WORK_STRUCTS), len(errors) - strict))
	return 1 if strict else 0


def offsets(source):
	model, _ = model_layout(source)
	structs = dict(header_structs())
	compiled = compiled_layout(list(structs.items()))
	lines = ["/*",
		" * Generated by test/layout.py from m1n1's Python model of firmware",
		" * 13.5 on a G13 (proxyclient/m1n1/fw/agx, MIT): every field the",
		" * model and agx_fw_13_5.h both name, at the model's offset, and",
		" * every structure's size. Do not edit.",
		" */",
		"#ifndef AGX_FW_OFFSETS_13_5_H",
		"#define AGX_FW_OFFSETS_13_5_H", "",
		"#ifndef AGX_NO_OFFSET_CHECKS", "",
		"#include <stddef.h>", ""]
	count = 0
	for struct, cls in STRUCTS.items():
		msize, mfields = model[cls]
		by_name = {f: off for f, off, sz in mfields}
		lines.append("static_assert(sizeof(agx::%s) %s %#x, \"%s\");"
			% (struct, ">=" if struct in LARGER else "==", msize, struct))
		layout = compiled[struct][1]
		for f, ftype, arr in structs[struct]:
			mname = ALIASES.get((struct, f), f)
			if (struct, f) in KNOWN:
				continue
			if mname in by_name and (layout.get(f, (-1,))[0] == by_name[mname] or not
					(arr and re.match(r"^_*(unk|pad)", f))):
				lines.append("static_assert(offsetof(agx::%s, %s) == %#x, "
					"\"%s.%s\");" % (struct, f, by_name[mname], struct, f))
				count += 1
		lines.append("")
	lines += ["#endif\t// AGX_NO_OFFSET_CHECKS", "",
		"#endif\t// AGX_FW_OFFSETS_13_5_H", ""]
	open(OFFSETS, "w").write("\n".join(lines))
	print("%s: %d sizes, %d offsets" % (OFFSETS, len(STRUCTS), count))


def main():
	if len(sys.argv) < 3:
		print(__doc__)
		return 2
	command, source = sys.argv[1], sys.argv[2]
	if command == "check":
		return check(source)
	if command == "offsets":
		offsets(source)
		return 0
	if command == "table":
		_, text = model_layout(source)
		open(TABLE, "w").write("# m1n1's model of firmware 13.5, G13 "
			"(test/m1n1_layout.py): class size, then field offset size\n"
			+ text)
		print(TABLE)
		return 0
	print(__doc__)
	return 2


if __name__ == "__main__":
	sys.exit(main())
