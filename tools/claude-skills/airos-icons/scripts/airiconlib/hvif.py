"""Read and write HVIF ("ncif") vector icons, as src/libs/icon/flat_icon does.

An icon is {"styles": [...], "paths": [...], "shapes": [...]} on a 64 x 64
canvas:

  style  {"color": (r, g, b, a)} or {"gradient": type, "matrix": [6 floats],
         "stops": [(offset 0..1, (r, g, b, a)), ...]}
  path   {"closed": bool, "points": [((x, y), (in x, in y), (out x, out y))]}
  shape  {"style": index, "paths": [indexes], "matrix": [6] or None,
         "hinting": bool, "lod": (min byte, max byte) or None,
         "transformers": [{"type": "stroke", "width": int, "join": 0..4,
         "cap": 0..2, "miter": int}, ...]}

A matrix is [sx, shy, shx, sy, tx, ty]: x' = x * sx + y * shx + tx.
"""
import struct

MAGIC = b"ncif"
LINEAR, CIRCULAR, DIAMOND, CONIC, XY, SQRT_XY = range(6)
JOIN_MITER, JOIN_ROUND, JOIN_BEVEL = 0, 2, 3
CAP_BUTT, CAP_SQUARE, CAP_ROUND = 0, 1, 2
LOD_STEP = 63.75
	# a visibility scale of 1.0 (64 pixels) is stored as 63.75


class HVIFError(ValueError):
	pass


def quantize(v):
	"""The value a coordinate has after it was written and read."""
	v = max(-128.0, min(192.0, v))
	if abs(v - round(v)) < 0.004 and -32 <= round(v) <= 95:
		return float(round(v))
	return min(32767, int(round((v + 128.0) * 102.0))) / 102.0 - 128.0


def _coord(v):
	v = quantize(v)
	if v == round(v) and -32 <= v <= 95:
		return bytes([int(v) + 32])
	value = min(32767, int(round((v + 128.0) * 102.0))) | 0x8000
	return bytes([value >> 8, value & 255])


def _float24(v):
	if v == 0:
		return b"\0\0\0"
	bits = struct.unpack("<I", struct.pack("<f", v))[0]
	exponent = ((bits >> 23) & 255) - 127
	if exponent >= 32 or exponent < -32:
		return b"\0\0\0"
	short = ((bits >> 31) << 23) | ((exponent + 32) << 17) | ((bits & 0x7fffff) >> 6)
	return bytes([short >> 16, (short >> 8) & 255, short & 255])


def _color(color, alpha, gray):
	r, g, b, a = color
	return bytes(([r] if gray else [r, g, b]) + ([a] if alpha else []))


def _encode_style(style):
	if "color" in style:
		c = style["color"]
		gray, alpha = c[0] == c[1] == c[2], c[3] != 255
		kind = {(False, True): 1, (False, False): 3, (True, True): 4, (True, False): 5}[gray, alpha]
		return bytes([kind]) + _color(c, alpha, gray)
	stops = style["stops"]
	alpha = any(c[3] != 255 for _, c in stops)
	gray = all(c[0] == c[1] == c[2] for _, c in stops)
	matrix = style.get("matrix")
	flags = (2 if matrix else 0) | (0 if alpha else 4) | (16 if gray else 0)
	data = bytes([2, style["gradient"], flags, len(stops)])
	if matrix:
		data += b"".join(_float24(v) for v in matrix)
	for offset, color in stops:
		data += bytes([max(0, min(255, int(round(offset * 255))))]) + _color(color, alpha, gray)
	return data


def _encode_path(path):
	points = [tuple((quantize(x), quantize(y)) for x, y in point) for point in path["points"]]
	if len(points) > 255:
		raise HVIFError("a path has %d points, HVIF allows 255" % len(points))
	closed = 2 if path["closed"] else 0
	pair = lambda p: _coord(p[0]) + _coord(p[1])
	if all(p == i == o for p, i, o in points):
		best = bytes([closed | 8, len(points)]) + b"".join(pair(p) for p, _, _ in points)
	else:
		best = bytes([closed, len(points)]) + b"".join(pair(q) for point in points for q in point)
	commands, data, last = [], b"", (0.0, 0.0)
	for p, i, o in points:
		if p == i == o:
			if p[0] == last[0]:
				commands.append(1)
				data += _coord(p[1])
			elif p[1] == last[1]:
				commands.append(0)
				data += _coord(p[0])
			else:
				commands.append(2)
				data += pair(p)
		else:
			commands.append(3)
			data += pair(p) + pair(i) + pair(o)
		last = p
	packed = bytearray((len(commands) + 3) // 4)
	for k, command in enumerate(commands):
		packed[k // 4] |= command << (k % 4 * 2)
	alternative = bytes([closed | 4, len(points)]) + bytes(packed) + data
	return min(best, alternative, key=len)


def _encode_shape(shape):
	data = bytes([10, shape["style"], len(shape["paths"])]) + bytes(shape["paths"])
	flags = 4 if shape.get("hinting") else 0
	extra = b""
	matrix = shape.get("matrix")
	if matrix:
		if tuple(matrix[:4]) == (1, 0, 0, 1):
			flags |= 32
			extra += _coord(matrix[4]) + _coord(matrix[5])
		else:
			flags |= 2
			extra += b"".join(_float24(v) for v in matrix)
	if shape.get("lod"):
		flags |= 8
		extra += bytes(shape["lod"])
	transformers = shape.get("transformers") or []
	if transformers:
		flags |= 16
		extra += bytes([len(transformers)])
		for t in transformers:
			kind = t["type"]
			if kind in ("stroke", "contour"):
				width = int(round(t["width"]))
				if abs(width - t["width"]) > 1e-6 or not -128 <= width <= 127:
					raise HVIFError("a stroke is %g wide: HVIF stores whole numbers" % t["width"])
				options = t.get("join", 0) | (t.get("cap", 0) << 4 if kind == "stroke" else 0)
				extra += bytes([23 if kind == "stroke" else 21, width + 128, options, t.get("miter", 4)])
			elif kind == "affine":
				extra += b"\x14" + struct.pack("<6f", *t["matrix"])
			else:
				extra += b"\x16" + b"".join(_float24(v) for v in t["matrix"])
	return data + bytes([flags]) + extra


def encode(icon):
	data = MAGIC
	for name, function in (("styles", _encode_style), ("paths", _encode_path), ("shapes", _encode_shape)):
		items = icon[name]
		if len(items) > 255:
			raise HVIFError("%d %s, HVIF allows 255" % (len(items), name))
		data += bytes([len(items)]) + b"".join(function(item) for item in items)
	return data


class _Reader:
	def __init__(self, data):
		self.data = data
		self.at = 0

	def u8(self):
		if self.at >= len(self.data):
			raise HVIFError("the icon data ends early")
		self.at += 1
		return self.data[self.at - 1]

	def coord(self):
		v = self.u8()
		return ((v & 127) << 8 | self.u8()) / 102.0 - 128.0 if v & 128 else v - 32.0

	def pair(self):
		return (self.coord(), self.coord())

	def float24(self):
		v = self.u8() << 16 | self.u8() << 8 | self.u8()
		if v == 0:
			return 0.0
		bits = (v >> 23) << 31 | (((v >> 17) & 63) - 32 + 127) << 23 | (v & 0x1ffff) << 6
		return struct.unpack("<f", struct.pack("<I", bits))[0]

	def color(self, alpha, gray):
		if gray:
			r = g = b = self.u8()
		else:
			r, g, b = self.u8(), self.u8(), self.u8()
		return (r, g, b, self.u8() if alpha else 255)


def decode(data):
	if data[:4] != MAGIC:
		raise HVIFError("not an HVIF icon (it does not start with 'ncif')")
	r = _Reader(data)
	r.at = 4
	styles, paths, shapes = [], [], []
	for _ in range(r.u8()):
		kind = r.u8()
		if kind in (1, 3, 4, 5):
			styles.append({"color": r.color(kind in (1, 4), kind in (4, 5))})
		elif kind == 2:
			gradient, flags, count = r.u8(), r.u8(), r.u8()
			matrix = [r.float24() for _ in range(6)] if flags & 2 else None
			stops = []
			for _ in range(count):
				offset = r.u8() / 255.0
				stops.append((offset, r.color(not flags & 4, bool(flags & 16))))
			styles.append({"gradient": gradient, "matrix": matrix, "stops": stops})
		else:
			raise HVIFError("unknown style type %d" % kind)
	for _ in range(r.u8()):
		flags, count = r.u8(), r.u8()
		points = []
		if flags & 8:
			for _ in range(count):
				p = r.pair()
				points.append((p, p, p))
		elif flags & 4:
			packed = [r.u8() for _ in range((count + 3) // 4)]
			last = (0.0, 0.0)
			for k in range(count):
				command = packed[k // 4] >> (k % 4 * 2) & 3
				if command == 3:
					points.append((r.pair(), r.pair(), r.pair()))
				else:
					p = (r.coord(), last[1]) if command == 0 else (last[0], r.coord()) if command == 1 else r.pair()
					points.append((p, p, p))
				last = points[-1][0]
		else:
			points = [(r.pair(), r.pair(), r.pair()) for _ in range(count)]
		paths.append({"closed": bool(flags & 2), "points": points})
	for _ in range(r.u8()):
		if r.u8() != 10:
			raise HVIFError("unknown shape type")
		shape = {"style": r.u8()}
		shape["paths"] = [r.u8() for _ in range(r.u8())]
		flags = r.u8()
		shape["hinting"] = bool(flags & 4)
		shape["matrix"] = None
		if flags & 2:
			shape["matrix"] = [r.float24() for _ in range(6)]
		elif flags & 32:
			shape["matrix"] = [1, 0, 0, 1, r.coord(), r.coord()]
		shape["lod"] = (r.u8(), r.u8()) if flags & 8 else None
		shape["transformers"] = []
		for _ in range(r.u8() if flags & 16 else 0):
			kind = r.u8()
			if kind in (21, 23):
				width, options, miter = r.u8() - 128, r.u8(), r.u8()
				shape["transformers"].append({"type": "stroke" if kind == 23 else "contour", "width": width,
					"join": options & 15 if kind == 23 else options, "cap": options >> 4 if kind == 23 else 0, "miter": miter})
			elif kind == 20:
				raw = bytes(r.u8() for _ in range(24))
				shape["transformers"].append({"type": "affine", "matrix": list(struct.unpack("<6f", raw))})
			elif kind == 22:
				shape["transformers"].append({"type": "perspective", "matrix": [r.float24() for _ in range(9)]})
			else:
				raise HVIFError("unknown transformer %d" % kind)
		shapes.append(shape)
	return {"styles": styles, "paths": paths, "shapes": shapes}


def visible(shape, size):
	"""Whether a shape is drawn at \a size pixels (PathSourceShape::Visible)."""
	if not shape.get("lod"):
		return True
	low, high = shape["lod"][0] / LOD_STEP, shape["lod"][1] / LOD_STEP
	scale = size / 64.0
	return scale >= low - 1e-7 and (scale <= high + 1e-7 or high >= 4.0)


def lod(first, last):
	"""The visibility range of the pixel sizes first to last (None: no limit)."""
	if first is None and last is None:
		return None
	low = 0 if first is None else max(0, first - 1)
	high = 255 if last is None or last >= 255 else last
	return (low, high)


def rdef(data, name="vector_icon"):
	"""The icon as a resource for an .rdef file, in the usual layout.

	"vector_icon" is the application icon; other icons are written as
	resource(id, "name") #'VICN' array.
	"""
	text = data.hex().upper()
	lines = "\n".join("\t$\"%s\"" % text[i:i + 64] for i in range(0, len(text), 64))
	kind = "vector_icon" if name == "vector_icon" else "%s #'VICN'" % name
	return "resource%s%s array {\n%s\n};\n" % (" " if name == "vector_icon" else "", kind, lines)


def header(icons):
	"""C arrays for icons compiled into the program: [(name, data), ...]."""
	out = []
	for name, data in icons:
		values = ["0x%02x" % b for b in data]
		rows = ["\t" + ", ".join(values[i:i + 12]) for i in range(0, len(values), 12)]
		out.append("static const unsigned char k%sIcon[] = {\n%s\n};\n" % (name, ",\n".join(rows)))
	return "\n".join(out)
