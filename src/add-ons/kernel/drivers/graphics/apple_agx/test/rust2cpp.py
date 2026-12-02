#!/usr/bin/env python3
# Copyright 2026, air/OS. All rights reserved.
# Distributed under the terms of the MIT License.
#
# Transcribes the firmware structures of the Asahi Linux GPU driver
# (drivers/gpu/drm/asahi/fw/*.rs of github.com/AsahiLinux/linux, commit
# 201be96df565 for agx_fw_13_5.h; "GPL-2.0-only OR MIT", used under MIT)
# into C++ for one firmware version and GPU generation (V and G below):
# every #[ver(...)] condition is evaluated, every type is mapped to one of
# fixed size (the Rust's U32, U64 and GPU pointers are packed: agx_u32,
# agx_u64, agx_gpu_pointer). Nothing of the Asahi tree is kept here: fetch
# it read-only to use this.
#
#   rust2cpp.py <fw/initdata.rs> <fw/channels.rs> ... --struct Name ...
#
# Prints the C++ struct definitions on stdout, in the order asked for;
# layout.py then checks them against m1n1's model.

import re
import sys

VERSIONS = ["V12_1", "V12_3", "V12_4", "V13_0B4", "V13_0B5", "V13_0B6",
	"V13_2", "V13_3", "V13_5B4", "V13_5", "V14_7"]
GPUS = ["G13", "G14", "G14X", "G15", "G15X"]
V = "V13_5"
G = "G13"

PACKED = ("GpuStatsVtx", "FaultInfo", "UatLevelInfo")

CONSTS = {
	"DEVICECONTROL_SZ::ver": 0x2c,
	"MAX_CORES_PER_CLUSTER::ver": 8,
	"EVENT_SZ": 0x34,
	"STATS_SZ::ver": 0x3c,
	"IO_MAPPING_COUNT::ver": 0x19,
	"MAX_ATTACHMENTS": 16,
}


def eval_cond(cond):
	def atom(m):
		kind, op, val = m.groups()
		order = VERSIONS if kind == "V" else GPUS
		a = order.index(V if kind == "V" else G)
		b = order.index(val)
		return str({">=": a >= b, "<=": a <= b, "==": a == b, "!=": a != b,
			"<": a < b, ">": a > b}[op])
	expr = re.sub(r"\b(V|G)\s*(>=|<=|==|!=|<|>)\s*(\w+)", atom, cond)
	expr = expr.replace("&&", " and ").replace("||", " or ")
	if not re.match(r"^[\sTrueFalsandor()]+$", expr):
		raise ValueError("condition " + cond)
	return eval(expr)


def eval_num(expr):
	expr = expr.strip().strip("{}").strip()
	for k, v in CONSTS.items():
		expr = expr.replace(k, str(v))
	if not re.match(r"^[0-9a-fA-Fx_ +\-*()]+$", expr):
		raise ValueError("number " + expr)
	return eval(expr.replace("_", ""))


def split_generic(s):
	"""Splits "A, B<C, D>, E" at top-level commas."""
	out, depth, cur = [], 0, ""
	for ch in s:
		if ch in "<([{":
			depth += 1
		elif ch in ">)]}":
			depth -= 1
		if ch == "," and depth == 0:
			out.append(cur.strip())
			cur = ""
		else:
			cur += ch
	if cur.strip():
		out.append(cur.strip())
	return out


def map_type(t):
	"""Returns (C++ base type, [array dims]) or None to drop the field."""
	t = t.strip()
	# a micro sequence operation's header is a u32 (microseq.rs, OpHeader)
	if re.match(r"^(microseq::)?op::\w+$", t):
		return "uint32", []
	t = re.sub(r"^(super::|channels::|raw::|crate::fw::\w+::|fw::\w+::"
		r"|\w+::raw::|workqueue::|event::|job::|buffer::|initdata::)+", "", t)
	simple = {
		"u8": "uint8", "u16": "uint16", "u32": "uint32", "u64": "uint64",
		"i8": "int8", "i16": "int16", "i32": "int32", "i64": "int64",
		"bool": "uint8", "F32": "agx_f32", "U32": "agx_u32",
		"U64": "agx_u64", "AtomicU32": "uint32", "AtomicU64": "uint64",
		"AtomicI32": "int32", "Stamp": "uint32", "FwStamp": "uint32",
		"PipeType": "uint32", "CommandType": "uint32", "EventValue": "uint32",
	}
	if t in simple:
		return simple[t], []
	if t.startswith("PhantomData"):
		return None
	m = re.match(r"^Pad<(.*)>$", t)
	if m:
		return "uint8", [eval_num(m.group(1))]
	m = re.match(r"^Array<(.*)>$", t)
	if m:
		n, inner = split_generic(m.group(1))
		base, dims = map_type(inner)
		return base, [eval_num(n)] + dims
	m = re.match(r"^\[(.*);(.*)\]$", t)
	if m:
		base, dims = map_type(m.group(1))
		return base, [eval_num(m.group(2))] + dims
	if re.match(r"^(Option<)?\s*Gpu(Weak)?Pointer<", t):
		return "agx_gpu_pointer", []
	if t.startswith("ChannelRing<"):
		return "ChannelRing", []
	if t.startswith("Option<"):
		raise ValueError("option " + t)
	m = re.match(r"^(\w+)(::ver)?(<.*>)?$", t)
	if m:
		return m.group(1), []
	raise ValueError("type " + t)


def find_structs(text):
	"""Yields (name, body) of every struct with a body in braces."""
	for m in re.finditer(r"pub\(crate\)\s+struct\s+(\w+)\s*(<[^{]*?>)?\s*\{",
			text):
		start = m.end()
		depth, i = 1, start
		while depth:
			if text[i] == "{":
				depth += 1
			elif text[i] == "}":
				depth -= 1
			i += 1
		yield m.group(1), text[start:i - 1]


def parse_fields(body):
	# drop comments
	body = re.sub(r"//[^\n]*", "", body)
	conds = []

	def keep(m):
		conds.append(m.group(1))
		return " @VER%d@ " % (len(conds) - 1)
	body = re.sub(r"#\[ver\((.*?)\)\]", keep, body)
	body = re.sub(r"#\[[^\]]*\]", " ", body)
	fields, pending_ver = [], None
	for item in split_generic(body):
		item = item.strip()
		while True:
			m = re.match(r"^@VER(\d+)@\s*", item)
			if m:
				c = conds[int(m.group(1))]
				pending_ver = c if pending_ver is None \
					else pending_ver + " && " + c
				item = item[m.end():]
				continue
			break
		if not item:
			continue
		m = re.match(r"^(pub\(crate\)\s+)?(\w+)\s*:\s*(.*)$", item, re.S)
		if not m:
			raise ValueError("field " + item)
		name, typ = m.group(2), " ".join(m.group(3).split())
		cond, pending_ver = pending_ver, None
		if cond is not None and not eval_cond(cond):
			continue
		mapped = map_type(typ)
		if mapped is None:
			continue
		fields.append((name, mapped[0], mapped[1], typ))
	return fields


def main():
	args = sys.argv[1:]
	files = []
	wanted = []
	while args:
		a = args.pop(0)
		if a == "--struct":
			wanted.append(args.pop(0))
		else:
			files.append(a)
	structs = {}
	for f in files:
		text = open(f).read()
		for name, body in find_structs(text):
			# several versions of a name: the last one with fields wins only
			# if the first had none
			structs.setdefault(name, body)
	for name in wanted:
		fields = parse_fields(structs[name])
		print("struct %s {" % name)
		packed = name in PACKED
		for fname, base, dims, rust in fields:
			d = "".join("[%#x]" % n if n >= 10 else "[%d]" % n for n in dims)
			print("\t%s %s%s;" % (base, fname, d))
		print("} __attribute__((packed));\n" if packed else "};\n")


if __name__ == "__main__":
	main()
