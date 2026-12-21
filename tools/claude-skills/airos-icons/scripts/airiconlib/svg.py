"""Read the SVG subset icons are drawn in.

The result is a scene: a list of items in painting order, on the 64 x 64
canvas of HVIF, each one either filled or stroked:

  {"contours": [{"closed": bool, "points": [(p, in, out)]}], "paint": ...,
   "stroke": None or {"width", "join", "cap", "miter"}, "sizes": (first,
   last) or None, "name": str}

paint is (r, g, b, a) or {"gradient", "matrix", "stops"}. What HVIF cannot
say (text, filters, clipping, blurs, patterns) is an error, not a surprise on
the device.
"""
import math
import re
import xml.etree.ElementTree as ET

from . import hvif
from .render import area, flatten, multiply

INK = (0, 0, 0, 255)
KAPPA = 0.5522847498
NAMED = {"black": "000000", "white": "ffffff", "red": "ff0000", "green": "008000", "blue": "0000ff", "gray": "808080",
	"grey": "808080", "orange": "ffa500", "yellow": "ffff00", "silver": "c0c0c0"}
INHERITED = ("fill", "stroke", "stroke-width", "stroke-linecap", "stroke-linejoin", "stroke-miterlimit", "fill-rule",
	"fill-opacity", "stroke-opacity", "color", "data-sizes")
IGNORED = {"title", "desc", "metadata", "defs", "linearGradient", "radialGradient"}


class SVGError(ValueError):
	pass


def color(text, current=INK):
	text = text.strip()
	if text == "currentColor":
		return current
	if text.lower() in NAMED:
		text = "#" + NAMED[text.lower()]
	if text.startswith("#"):
		digits = text[1:]
		if len(digits) in (3, 4):
			digits = "".join(c * 2 for c in digits)
		if len(digits) in (6, 8):
			values = [int(digits[i:i + 2], 16) for i in range(0, len(digits), 2)]
			return tuple(values + [255])[:4]
	match = re.match(r"rgba?\(([^)]*)\)", text)
	if match:
		parts = [p for p in re.split(r"[\s,/]+", match.group(1).strip()) if p]
		values = [int(round(float(p[:-1]) * 2.55 if p.endswith("%") else float(p))) for p in parts[:3]]
		alpha = 255 if len(parts) < 4 else int(round(255 * _ratio(parts[3])))
		return tuple(values + [alpha])
	raise SVGError("cannot read the color '%s'" % text)


def _ratio(text):
	return float(text[:-1]) / 100 if str(text).endswith("%") else float(text)


def _length(text, whole=None):
	text = str(text).strip()
	if text.endswith("%"):
		return float(text[:-1]) / 100 * (whole or 1)
	return float(re.sub(r"(px|pt)$", "", text))


def transform(text):
	matrix = [1, 0, 0, 1, 0, 0]
	for name, arguments in re.findall(r"(\w+)\s*\(([^)]*)\)", text or ""):
		v = [float(a) for a in re.split(r"[\s,]+", arguments.strip()) if a]
		if name == "matrix":
			step = v
		elif name == "translate":
			step = [1, 0, 0, 1, v[0], v[1] if len(v) > 1 else 0]
		elif name == "scale":
			step = [v[0], 0, 0, v[1] if len(v) > 1 else v[0], 0, 0]
		elif name == "rotate":
			c, s = math.cos(math.radians(v[0])), math.sin(math.radians(v[0]))
			step = [c, s, -s, c, 0, 0]
			if len(v) > 2:
				step = multiply(multiply([1, 0, 0, 1, -v[1], -v[2]], step), [1, 0, 0, 1, v[1], v[2]])
		elif name == "skewX":
			step = [1, 0, math.tan(math.radians(v[0])), 1, 0, 0]
		elif name == "skewY":
			step = [1, math.tan(math.radians(v[0])), 0, 1, 0, 0]
		else:
			raise SVGError("unknown transform '%s'" % name)
		matrix = multiply(step, matrix)
	return matrix


def apply(m, p):
	return (p[0] * m[0] + p[1] * m[2] + m[4], p[0] * m[1] + p[1] * m[3] + m[5])


class _Contours:
	"""Collects contours; every point keeps its incoming and outgoing handle."""
	def __init__(self):
		self.done = []
		self.points = []

	def move(self, p):
		self.finish(False)
		self.points = [[p, p, p]]

	def line(self, p):
		self.points.append([p, p, p])

	def curve(self, a, b, p):
		self.points[-1][2] = a
		self.points.append([p, b, p])

	def finish(self, closed):
		points = self.points
		if closed and len(points) > 1 and math.dist(points[0][0], points[-1][0]) < 1e-6:
			points[0][1] = points[-1][1] if points[-1][1] != points[-1][0] else points[0][0]
			points.pop()
		if len(points) > 1:
			self.done.append({"closed": closed, "points": [tuple(p) for p in points]})
		self.points = []


def _arc(p0, rx, ry, angle, large, sweep, p1):
	"""An SVG arc as cubic pieces, split at the ellipse's own extremes so that
	its sides stay on curve points."""
	if p0 == p1:
		return []
	rx, ry = abs(rx), abs(ry)
	if rx == 0 or ry == 0:
		return [(p0, p1, p1)]
	c, s = math.cos(math.radians(angle)), math.sin(math.radians(angle))
	dx, dy = (p0[0] - p1[0]) / 2, (p0[1] - p1[1]) / 2
	x, y = c * dx + s * dy, -s * dx + c * dy
	grow = (x / rx) ** 2 + (y / ry) ** 2
	if grow > 1:
		rx, ry = rx * math.sqrt(grow), ry * math.sqrt(grow)
	top = max(0.0, (rx * ry) ** 2 - (rx * y) ** 2 - (ry * x) ** 2)
	k = math.sqrt(top / ((rx * y) ** 2 + (ry * x) ** 2)) * (-1 if large == sweep else 1)
	cx, cy = k * rx * y / ry, -k * ry * x / rx
	ox, oy = c * cx - s * cy + (p0[0] + p1[0]) / 2, s * cx + c * cy + (p0[1] + p1[1]) / 2
	a0 = math.atan2((y - cy) / ry, (x - cx) / rx)
	a1 = math.atan2((-y - cy) / ry, (-x - cx) / rx)
	if sweep and a1 < a0:
		a1 += 2 * math.pi
	elif not sweep and a1 > a0:
		a1 -= 2 * math.pi
	stops, quarter = [a0], math.pi / 2
	low, high = min(a0, a1), max(a0, a1)
	inner = [i * quarter for i in range(int(math.floor(low / quarter)), int(math.ceil(high / quarter)) + 1)
		if low + 0.02 < i * quarter < high - 0.02]
	stops += inner if a1 > a0 else inner[::-1]
	stops.append(a1)

	def at(a, along=0.0):
		u, v = rx * (math.cos(a) - along * math.sin(a)), ry * (math.sin(a) + along * math.cos(a))
		return (c * u - s * v + ox, s * u + c * v + oy)
	out = []
	for a, b in zip(stops, stops[1:]):
		t = 4 / 3 * math.tan((b - a) / 4)
		out.append((at(a, t), at(b, -t), at(b)))
	out[-1] = (out[-1][0], out[-1][1], p1)
	return out


def path_data(text):
	numbers = {"M": 2, "L": 2, "H": 1, "V": 1, "C": 6, "S": 4, "Q": 4, "T": 2, "A": 7, "Z": 0}
	at, out = 0, _Contours()
	position, start, handle, previous = (0.0, 0.0), (0.0, 0.0), None, ""
	separator = re.compile(r"[\s,]*")
	number = re.compile(r"[+-]?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?")

	def read(flag=False):
		nonlocal at
		at = separator.match(text, at).end()
		if flag:
			at += 1
			return float(text[at - 1])
		match = number.match(text, at)
		if not match:
			raise SVGError("path data is broken at '%s'" % text[at:at + 12])
		at = match.end()
		return float(match.group())
	command = ""
	while True:
		at = separator.match(text, at).end()
		if at >= len(text):
			break
		if text[at].isalpha():
			command = text[at]
			at += 1
		elif command in "zZ":
			raise SVGError("path data continues after a closed path without a command")
		kind = command.upper()
		if kind not in numbers:
			raise SVGError("unknown path command '%s'" % command)
		v = [read(kind == "A" and i in (3, 4)) for i in range(numbers[kind])]
		base = position if command.islower() else (0.0, 0.0)
		pairs = [(v[i] + base[0], v[i + 1] + base[1]) for i in range(0, len(v) - 1, 2)] if kind not in "HVA" else []
		if kind != "M" and kind != "Z" and not out.points:
			out.move(start)
		if kind == "M":
			out.move(pairs[0])
			position = start = pairs[0]
			command = "l" if command == "m" else "L"
		elif kind == "Z":
			out.finish(True)
			position = start
		elif kind in "LHV":
			target = pairs[0] if kind == "L" else (v[0] + base[0], position[1]) if kind == "H" else (position[0], v[0] + base[1])
			if target != position:
				out.line(target)
			position = target
		elif kind in "CS":
			if kind == "S":
				mirrored = (2 * position[0] - handle[0], 2 * position[1] - handle[1]) if previous in "CS" and handle else position
				pairs.insert(0, mirrored)
			out.curve(*pairs)
			handle, position = pairs[1], pairs[2]
		elif kind in "QT":
			if kind == "T":
				q = (2 * position[0] - handle[0], 2 * position[1] - handle[1]) if previous in "QT" and handle else position
				pairs.insert(0, q)
			q, target = pairs
			out.curve(tuple(position[i] + (q[i] - position[i]) * 2 / 3 for i in (0, 1)),
				tuple(target[i] + (q[i] - target[i]) * 2 / 3 for i in (0, 1)), target)
			handle, position = q, target
		else:
			target = (v[5] + base[0], v[6] + base[1])
			for a, b, p in _arc(position, v[0], v[1], v[2], bool(v[3]), bool(v[4]), target):
				out.curve(a, b, p)
			position = target
		previous = kind
	out.finish(False)
	return out.done


def _rounded(x, y, w, h, rx, ry):
	out = _Contours()
	rx, ry = min(rx, w / 2), min(ry, h / 2)
	if rx <= 0 or ry <= 0:
		out.move((x, y))
		for p in ((x + w, y), (x + w, y + h), (x, y + h)):
			out.line(p)
	else:
		a, b = rx * (1 - KAPPA), ry * (1 - KAPPA)
		def go(p):
			if math.dist(out.points[-1][0], p) > 1e-9:
				out.line(p)
		out.move((x + rx, y))
		go((x + w - rx, y))
		out.curve((x + w - a, y), (x + w, y + b), (x + w, y + ry))
		go((x + w, y + h - ry))
		out.curve((x + w, y + h - b), (x + w - a, y + h), (x + w - rx, y + h))
		go((x + rx, y + h))
		out.curve((x + a, y + h), (x, y + h - b), (x, y + h - ry))
		go((x, y + ry))
		out.curve((x, y + b), (x + a, y), (x + rx, y))
	out.finish(True)
	return out.done


def _geometry(tag, a, box):
	n = lambda key, default=0.0, whole=None: _length(a[key], whole) if key in a else default
	w, h = box
	if tag == "path":
		return path_data(a.get("d", ""))
	if tag == "rect":
		rx = n("rx", n("ry", 0.0))
		return _rounded(n("x", 0, w), n("y", 0, h), n("width", 0, w), n("height", 0, h), rx, n("ry", rx))
	if tag in ("circle", "ellipse"):
		rx, ry = (n("r"), n("r")) if tag == "circle" else (n("rx"), n("ry"))
		return _rounded(n("cx") - rx, n("cy") - ry, 2 * rx, 2 * ry, rx, ry)
	out = _Contours()
	if tag == "line":
		out.move((n("x1"), n("y1")))
		out.line((n("x2"), n("y2")))
	else:
		v = [float(t) for t in re.split(r"[\s,]+", a.get("points", "").strip()) if t]
		if len(v) < 4:
			return []
		out.move((v[0], v[1]))
		for i in range(2, len(v) - 1, 2):
			out.line((v[i], v[i + 1]))
	out.finish(tag == "polygon")
	return out.done


def segments(contour):
	"""The cubic pieces (p0, handle, handle, p1) of a contour."""
	points = contour["points"]
	pairs = list(zip(points, points[1:] + points[:1] if contour["closed"] else points[1:]))
	return [(a[0], a[2], b[1], b[0]) for a, b in pairs]


def _closed(contour):
	"""The contour as a fill sees it. One that ends where it began without
	saying "close" has that point twice: join them."""
	points = contour["points"]
	if not contour["closed"] and len(points) > 2 and math.dist(points[0][0], points[-1][0]) < 1e-6:
		points = [(points[0][0], points[-1][1], points[0][2])] + points[1:-1]
	return {"closed": True, "points": points}


def contour_of(pieces, closed):
	points = []
	for i, piece in enumerate(pieces):
		incoming = pieces[i - 1][2] if i or closed else piece[0]
		points.append((piece[0], incoming, piece[1]))
	if not closed:
		points.append((pieces[-1][3], pieces[-1][2], pieces[-1][3]))
	return {"closed": closed, "points": points}


def split_extremes(contour):
	"""Adds a curve point wherever a curve turns around horizontally or
	vertically, so that round sides can be aligned like straight ones."""
	out = []
	for p0, p1, p2, p3 in segments(contour):
		if p1 == p0 and p2 == p3:
			out.append((p0, p1, p2, p3))
			continue
		cuts = set()
		for i in (0, 1):
			d0, d1, d2 = p1[i] - p0[i], p2[i] - p1[i], p3[i] - p2[i]
			a, b, c = d0 - 2 * d1 + d2, 2 * (d1 - d0), d0
			if abs(a) < 1e-9:
				roots = [-c / b] if abs(b) > 1e-9 else []
			else:
				q = b * b - 4 * a * c
				roots = [(-b + s * math.sqrt(q)) / (2 * a) for s in (1, -1)] if q > 0 else []
			cuts |= {round(t, 6) for t in roots if 0.03 < t < 0.97}
		done = 0.0
		for t in sorted(cuts):
			u = (t - done) / (1 - done)
			mix = lambda m, n: tuple(m[i] + (n[i] - m[i]) * u for i in (0, 1))
			ab, bc, cd = mix(p0, p1), mix(p1, p2), mix(p2, p3)
			abc, bcd = mix(ab, bc), mix(bc, cd)
			middle = mix(abc, bcd)
			out.append((p0, ab, abc, middle))
			p0, p1, p2, done = middle, bcd, cd, t
		out.append((p0, p1, p2, p3))
	return contour_of(out, contour["closed"])


def _inside(point, polygon):
	x, y = point
	inside = False
	for (x0, y0), (x1, y1) in zip(polygon, polygon[1:] + polygon[:1]):
		if (y0 > y) != (y1 > y) and x < x0 + (y - y0) * (x1 - x0) / (y1 - y0):
			inside = not inside
	return inside


def _reverse(contour):
	return {"closed": contour["closed"], "points": [(p, o, i) for p, i, o in reversed(contour["points"])]}


def even_odd(contours):
	"""HVIF only knows the non-zero rule: turn holes around instead."""
	polygons = [flatten(c)[0] for c in contours]
	out = []
	for i, contour in enumerate(contours):
		if len(polygons[i]) < 3:
			out.append(contour)
			continue
		a, b = polygons[i][0], polygons[i][1]
		probe = ((a[0] + b[0]) / 2, (a[1] + b[1]) / 2)
		depth = sum(_inside(probe, p) for j, p in enumerate(polygons) if j != i and len(p) > 2)
		out.append(contour if (area(polygons[i]) > 0) == (depth % 2 == 0) else _reverse(contour))
	return out


def _tag(element):
	return element.tag.split("}")[-1] if isinstance(element.tag, str) else ""


def _attributes(element):
	out = {k.split("}")[-1]: v for k, v in element.attrib.items()}
	for part in out.pop("style", "").split(";"):
		if ":" in part:
			key, value = part.split(":", 1)
			out[key.strip()] = value.strip()
	return out


def _gradients(root):
	found = {}
	for element in root.iter():
		if _tag(element) in ("linearGradient", "radialGradient"):
			a = _attributes(element)
			stops = []
			for stop in element:
				if _tag(stop) == "stop":
					s = _attributes(stop)
					c = color(s.get("stop-color", "black"))
					stops.append((_ratio(s.get("offset", "0")), c[:3] + (int(round(c[3] * _ratio(s.get("stop-opacity", "1")))),)))
			found[a.get("id")] = (_tag(element), a, stops)
	for name, (kind, a, stops) in list(found.items()):
		if not stops and a.get("href", "").lstrip("#") in found:
			_, base, stops = found[a["href"].lstrip("#")]
			found[name] = (kind, {**base, **a}, stops)
	return found


def _gradient(definition, contours, matrix, opacity):
	kind, a, stops = definition
	if not stops:
		raise SVGError("the gradient '%s' has no stops" % a.get("id"))
	xs = [p[0][0] for c in contours for p in c["points"]]
	ys = [p[0][1] for c in contours for p in c["points"]]
	own = transform(a.get("gradientTransform"))
	if a.get("gradientUnits", "objectBoundingBox") == "objectBoundingBox":
		own = multiply(own, [max(xs) - min(xs), 0, 0, max(ys) - min(ys), min(xs), min(ys)])
	n = lambda key, default: _length(a.get(key, default))
	if kind == "linearGradient":
		x1, y1, x2, y2 = n("x1", "0%"), n("y1", "0%"), n("x2", "100%"), n("y2", "0%")
		dx, dy = (x2 - x1) / 128, (y2 - y1) / 128
		base = [dx, dy, -dy, dx, (x1 + x2) / 2, (y1 + y2) / 2]
	else:
		r = n("r", "50%") / 64
		base = [r, 0, 0, r, n("cx", "50%"), n("cy", "50%")]
	return {"gradient": hvif.LINEAR if kind == "linearGradient" else hvif.CIRCULAR,
		"matrix": multiply(multiply(base, own), matrix),
		"stops": [(o, c[:3] + (int(round(c[3] * opacity)),)) for o, c in stops]}


def parse(text):
	"""Returns (scene, root attributes)."""
	try:
		root = ET.fromstring(text)
	except ET.ParseError as error:
		raise SVGError("not well-formed XML: %s" % error)
	if _tag(root) != "svg":
		raise SVGError("not an SVG file")
	attributes = _attributes(root)
	if "viewBox" in attributes:
		x, y, w, h = [float(v) for v in re.split(r"[\s,]+", attributes["viewBox"].strip())]
	else:
		x, y, w, h = 0, 0, _length(attributes.get("width", 64)), _length(attributes.get("height", 64))
	k = 64 / max(w, h)
	canvas = [k, 0, 0, k, (64 - w * k) / 2 - x * k, (64 - h * k) / 2 - y * k]
	gradients = _gradients(root)
	scene = []

	def walk(element, inherited, matrix, opacity):
		tag = _tag(element)
		if not tag or tag in IGNORED:
			return
		a = _attributes(element)
		style = {**inherited, **{key: a[key] for key in INHERITED if key in a and a[key] != "inherit"}}
		for bad in ("clip-path", "mask", "filter"):
			if a.get(bad, "none") != "none":
				raise SVGError("%s is not possible in HVIF: draw the resulting shape" % bad)
		if a.get("display") == "none" or a.get("visibility") == "hidden":
			return
		if element is not root:
			matrix = multiply(transform(a.get("transform")), matrix)
		opacity *= _ratio(a.get("opacity", "1"))
		if tag in ("svg", "g"):
			for child in element:
				walk(child, style, matrix, opacity)
			return
		if tag not in ("path", "rect", "circle", "ellipse", "line", "polyline", "polygon"):
			raise SVGError("<%s> is not possible in HVIF: draw it as paths" % tag)
		if a.get("stroke-dasharray", "none") != "none":
			raise SVGError("HVIF has no dashes: draw each one")
		contours = _geometry(tag, a, (w, h))
		if not contours:
			return
		current = color(style.get("color", "black"))
		sizes = None
		if style.get("data-sizes", "").strip():
			match = re.match(r"^(\d*)\s*-\s*(\d*)$", style["data-sizes"].strip())
			if not match:
				raise SVGError("data-sizes must be 'first-last' in pixels, such as '0-23' or '24-'")
			sizes = tuple(int(g) if g else None for g in match.groups())
		moved = [split_extremes({"closed": c["closed"], "points": [tuple(apply(matrix, q) for q in p) for p in c["points"]]})
			for c in contours]

		def paint(value, alpha):
			if value.startswith("url("):
				name = value[4:value.index(")")].strip("\"' #")
				if name not in gradients:
					raise SVGError("the gradient '%s' does not exist" % name)
				return _gradient(gradients[name], contours, matrix, alpha)
			c = color(value, current)
			return c[:3] + (int(round(c[3] * alpha)),)
		fill, line = style.get("fill", "black"), style.get("stroke", "none")
		name = a.get("id", tag)
		if fill != "none" and tag != "line":
			closed = [_closed(c) for c in moved]
			if style.get("fill-rule") == "evenodd":
				closed = even_odd(closed)
			scene.append({"contours": closed, "paint": paint(fill, opacity * _ratio(style.get("fill-opacity", "1"))),
				"stroke": None, "sizes": sizes, "name": name})
		if line != "none":
			width = _length(style.get("stroke-width", "1")) * math.sqrt(abs(matrix[0] * matrix[3] - matrix[1] * matrix[2]))
			joins = {"miter": hvif.JOIN_MITER, "round": hvif.JOIN_ROUND, "bevel": hvif.JOIN_BEVEL}
			caps = {"butt": hvif.CAP_BUTT, "round": hvif.CAP_ROUND, "square": hvif.CAP_SQUARE}
			scene.append({"contours": moved, "paint": paint(line, opacity * _ratio(style.get("stroke-opacity", "1"))),
				"stroke": {"width": width, "join": joins.get(style.get("stroke-linejoin", "miter"), 0),
					"cap": caps[style.get("stroke-linecap", "butt")],
					"miter": int(round(float(style.get("stroke-miterlimit", "4"))))}, "sizes": sizes, "name": name})
	walk(root, {}, canvas, 1.0)
	if not scene:
		raise SVGError("nothing to draw")
	return scene, attributes
