#!/usr/bin/env python3
# Copyright 2026, air/OS. All rights reserved.
# Distributed under the terms of the MIT License.
#
# agxcap_dump.py <file.agxcap>: what a capture of agxcap.so holds: the VM,
# the queue, the binds, the render command's fields, and which bytes of
# which buffer the GPU wrote.
import struct, sys

MAGIC = b"AGXCAP01"
names = {1: "params", 2: "vm", 3: "queue", 4: "submit", 5: "cmdbuf", 6: "bind",
	7: "bo_before", 8: "bo_after"}

def read(path):
	data = open(path, "rb").read()
	assert data[:8] == MAGIC
	off = 8
	recs = []
	while off < len(data):
		t, l = struct.unpack_from("<II", data, off)
		recs.append((t, data[off + 8: off + 8 + l]))
		off += 8 + l
	return recs

# struct drm_asahi_cmd_render, asahi_drm.h (MIT)
RENDER = [("flags", "I"), ("isp_zls_pixels", "I"), ("vdm_ctrl_stream_base", "Q"),
	("vertex_helper.binary", "I"), ("vertex_helper.cfg", "I"), ("vertex_helper.data", "Q"),
	("fragment_helper.binary", "I"), ("fragment_helper.cfg", "I"), ("fragment_helper.data", "Q"),
	("isp_scissor_base", "Q"), ("isp_dbias_base", "Q"), ("isp_oclqry_base", "Q"),
	("depth.base", "Q"), ("depth.comp_base", "Q"), ("depth.stride", "I"), ("depth.comp_stride", "I"),
	("stencil.base", "Q"), ("stencil.comp_base", "Q"), ("stencil.stride", "I"), ("stencil.comp_stride", "I"),
	("zls_ctrl", "Q"), ("ppp_multisamplectl", "Q"), ("sampler_heap", "Q"), ("ppp_ctrl", "I"),
	("width_px", "H"), ("height_px", "H"), ("layers", "H"), ("sampler_count", "H"),
	("utile_width_px", "B"), ("utile_height_px", "B"), ("samples", "B"), ("sample_size_B", "B"),
	("isp_merge_upper_x", "I"), ("isp_merge_upper_y", "I"),
	("bg.usc", "I"), ("bg.rsrc_spec", "I"), ("eot.usc", "I"), ("eot.rsrc_spec", "I"),
	("partial_bg.usc", "I"), ("partial_bg.rsrc_spec", "I"), ("partial_eot.usc", "I"), ("partial_eot.rsrc_spec", "I"),
	("isp_bgobjdepth", "I"), ("isp_bgobjvals", "I"),
	("ts_vtx.start.handle", "I"), ("ts_vtx.start.offset", "I"), ("ts_vtx.end.handle", "I"), ("ts_vtx.end.offset", "I"),
	("ts_frag.start.handle", "I"), ("ts_frag.start.offset", "I"), ("ts_frag.end.handle", "I"), ("ts_frag.end.offset", "I")]

def unpack_render(b):
	fmt = "<" + "".join(f for _, f in RENDER)
	size = struct.calcsize(fmt)
	vals = struct.unpack_from(fmt, b + bytes(max(0, size - len(b))))
	return dict(zip((n for n, _ in RENDER), vals)), size

def main(path):
	recs = read(path)
	before, after, binds = {}, {}, []
	for t, p in recs:
		if t == 1:
			v = struct.unpack_from("<QIIIIIII", p)
			vm = struct.unpack_from("<QQ", p, 0x50 if len(p) > 0x60 else 0)
			print(f"params: {len(p)} bytes, features {v[0]:#x}, gen {v[1]} variant {v[2]:#x} rev {v[3]}")
		elif t == 2:
			ks, ke, vid = struct.unpack_from("<QQI", p)
			print(f"vm: kernel {ks:#x}..{ke:#x} id {vid}")
		elif t == 3:
			fl, vid, prio, qid, usc = struct.unpack_from("<IIIIQ", p)
			print(f"queue: flags {fl:#x} vm {vid} priority {prio} id {qid} usc_exec_base {usc:#x}")
		elif t == 4:
			s = struct.unpack_from("<QQIIIIII", p)
			print(f"submit: flags {s[2]} queue {s[3]} in {s[4]} out {s[5]} cmdbuf {s[6]} bytes")
		elif t == 5:
			off = 0
			while off < len(p):
				ct, sz, vb, cb = struct.unpack_from("<HHHH", p, off)
				body = p[off + 8: off + 8 + sz]
				print(f"cmd type {ct} size {sz} vdm_barrier {vb:#x} cdm_barrier {cb:#x}")
				if ct == 0:
					r, rs = unpack_render(body)
					for k, v in r.items():
						print(f"  {k:28s} {v:#x}")
				elif ct in (2, 3, 4):
					for i in range(0, sz, 24):
						ptr, asz, pad, fl = struct.unpack_from("<QQII", body, i)
						print(f"  attachment {ptr:#x} size {asz:#x} flags {fl:#x}")
				off += 8 + sz
		elif t == 6:
			a, r, o, h, f = struct.unpack_from("<QQQII", p)
			binds.append((a, r, o, h, f))
		elif t in (7, 8):
			h, f, sz = struct.unpack_from("<IIQ", p)
			(before if t == 7 else after)[h] = (f, p[16:16 + sz])
	print("binds:")
	for a, r, o, h, f in sorted(binds):
		fl, data = before.get(h, (0, b""))
		nz = sum(1 for i in range(0, len(data), 4096) if any(data[i:i+4096]))
		changed = ""
		if h in after and after[h][1] != data:
			d = after[h][1]
			diff = [i for i in range(0, len(d), 16) if d[i:i+16] != data[i:i+16]]
			changed = f" WRITTEN: {len(diff)*16} bytes in {diff[0]:#x}..{diff[-1]+16:#x}"
		print(f"  {a:#014x}+{r:#09x} bo {h:4d} @{o:#x} bind {f:#x} gem {fl:#x}, {nz} non-zero 4K pages{changed}")

if __name__ == "__main__":
	main(sys.argv[1])
