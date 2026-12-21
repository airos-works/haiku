"""Draw HVIF icons the way air/OS does, in plain Python.

A port of src/libs/icon/IconRenderer.cpp and of the parts of Anti-Grain
Geometry it uses (curve subdivision, strokes, contours, the compound scan line
rasterizer, gamma 2.2), so that a preview shows the pixels the system will
draw. tests/compare_renderer.py checks it against the real renderer.
"""
import math

from . import hvif

GAMMA = 2.2
_DIR = [int(math.pow(i / 255.0, GAMMA) * 255 + 0.5) for i in range(256)]
_INV = [int(math.pow(i / 255.0, 1 / GAMMA) * 255 + 0.5) for i in range(256)]


# curves (agg::curve4_div)

def _bezier(p1, p2, p3, p4, tolerance, out, level=0):
	if level > 32:
		return
	x1, y1 = p1
	x2, y2 = p2
	x3, y3 = p3
	x4, y4 = p4
	x23, y23 = (x2 + x3) / 2, (y2 + y3) / 2
	dx, dy = x4 - x1, y4 - y1
	d2 = abs((x2 - x4) * dy - (y2 - y4) * dx)
	d3 = abs((x3 - x4) * dy - (y3 - y4) * dx)
	length = dx * dx + dy * dy
	if d2 > 1e-30 and d3 > 1e-30:
		if (d2 + d3) ** 2 <= tolerance * length:
			out.append((x23, y23))
			return
	elif d2 > 1e-30 or d3 > 1e-30:
		if max(d2, d3) ** 2 <= tolerance * length:
			out.append((x23, y23))
			return
	else:
		def off(x, y):
			t = ((x - x1) * dx + (y - y1) * dy) / length
			if t <= 0:
				return (x - x1) ** 2 + (y - y1) ** 2, t
			if t >= 1:
				return (x - x4) ** 2 + (y - y4) ** 2, t
			return (x - x1 - t * dx) ** 2 + (y - y1 - t * dy) ** 2, t
		if length == 0:
			e2, e3 = (x2 - x1) ** 2 + (y2 - y1) ** 2, (x3 - x4) ** 2 + (y3 - y4) ** 2
		else:
			(e2, t2), (e3, t3) = off(x2, y2), off(x3, y3)
			if 0 < t2 < 1 and 0 < t3 < 1:
				return
		if e2 > e3:
			if e2 < tolerance:
				out.append((x2, y2))
				return
		elif e3 < tolerance:
			out.append((x3, y3))
			return
	x12, y12, x34, y34 = (x1 + x2) / 2, (y1 + y2) / 2, (x3 + x4) / 2, (y3 + y4) / 2
	x123, y123, x234, y234 = (x12 + x23) / 2, (y12 + y23) / 2, (x23 + x34) / 2, (y23 + y34) / 2
	middle = ((x123 + x234) / 2, (y123 + y234) / 2)
	_bezier(p1, (x12, y12), (x123, y123), middle, tolerance, out, level + 1)
	_bezier(middle, (x234, y234), (x34, y34), p4, tolerance, out, level + 1)


def flatten(path, scale=1.0):
	"""A path's polygon: (points, closed)."""
	points = path["points"]
	if len(points) < 2:
		return [], False
	tolerance = (0.5 / scale) ** 2
	out = [points[0][0]]
	count = len(points)
	for k in range(1, count + (1 if path["closed"] else 0)):
		a, b = points[k - 1], points[k % count]
		if a[2] != a[0] or b[1] != b[0]:
			_bezier(a[0], a[2], b[1], b[0], tolerance, out)
		out.append(b[0])
	return out, path["closed"]


# strokes and contours (agg::math_stroke)

def _clean(points, closed):
	out = []
	for p in points:
		if not out or math.hypot(p[0] - out[-1][0], p[1] - out[-1][1]) > 1e-14:
			out.append(p)
	while closed and len(out) > 1 and math.hypot(out[0][0] - out[-1][0], out[0][1] - out[-1][1]) <= 1e-14:
		out.pop()
	return out


class _Stroker:
	def __init__(self, width, join, cap, miter):
		self.w = width / 2.0
		self.a = abs(self.w)
		self.sign = -1 if self.w < 0 else 1
		self.join_type, self.cap_type, self.limit = join, cap, miter
		self.da = math.acos(self.a / (self.a + 0.125)) * 2 if self.a else math.pi

	def arc(self, x, y, dx1, dy1, dx2, dy2):
		a1 = math.atan2(dy1 * self.sign, dx1 * self.sign)
		a2 = math.atan2(dy2 * self.sign, dx2 * self.sign)
		out = [(x + dx1, y + dy1)]
		if self.sign > 0 and a1 > a2:
			a2 += 2 * math.pi
		elif self.sign < 0 and a1 < a2:
			a2 -= 2 * math.pi
		n = int(abs(a2 - a1) / self.da)
		step = (a2 - a1) / (n + 1)
		for i in range(1, n + 1):
			out.append((x + math.cos(a1 + step * i) * self.w, y + math.sin(a1 + step * i) * self.w))
		out.append((x + dx2, y + dy2))
		return out

	def miter(self, v0, v1, v2, dx1, dy1, dx2, dy2, join, limit):
		ax, ay, bx, by = v0[0] + dx1, v0[1] - dy1, v1[0] + dx1, v1[1] - dy1
		cx, cy, ex, ey = v1[0] + dx2, v1[1] - dy2, v2[0] + dx2, v2[1] - dy2
		den = (bx - ax) * (ey - cy) - (by - ay) * (ex - cx)
		if abs(den) >= 1e-30:
			u = ((ay - cy) * (ex - cx) - (ax - cx) * (ey - cy)) / den
			xi, yi = ax + u * (bx - ax), ay + u * (by - ay)
			if math.hypot(v1[0] - xi, v1[1] - yi) <= self.a * limit:
				return [(xi, yi)]
		else:
			x2, y2 = bx, by
			if ((x2 - v0[0]) * dy1 - (v0[1] - y2) * dx1 < 0) != ((x2 - v2[0]) * dy1 - (v2[1] - y2) * dx1 < 0):
				return [(bx, by)]
		if join == 1:
			return [(bx, by), (cx, cy)]
		if join == 4:
			return self.arc(v1[0], v1[1], dx1, -dy1, dx2, -dy2)
		limit *= self.sign
		return [(bx + dy1 * limit, by + dx1 * limit), (cx - dy2 * limit, cy - dx2 * limit)]

	def join(self, v0, v1, v2):
		l1, l2 = math.hypot(v1[0] - v0[0], v1[1] - v0[1]), math.hypot(v2[0] - v1[0], v2[1] - v1[1])
		dx1, dy1 = self.w * (v1[1] - v0[1]) / l1, self.w * (v1[0] - v0[0]) / l1
		dx2, dy2 = self.w * (v2[1] - v1[1]) / l2, self.w * (v2[0] - v1[0]) / l2
		cross = (v2[0] - v1[0]) * (v1[1] - v0[1]) - (v2[1] - v1[1]) * (v1[0] - v0[0])
		if cross != 0 and (cross > 0) == (self.w > 0):
			return self.miter(v0, v1, v2, dx1, dy1, dx2, dy2, 1, max(min(l1, l2) / self.a, 1.01))
		kind = self.join_type
		if kind in (2, 3) and self.a - math.hypot((dx1 + dx2) / 2, (dy1 + dy2) / 2) < 0.0625:
			kind = 0
		if kind in (0, 1, 4):
			return self.miter(v0, v1, v2, dx1, dy1, dx2, dy2, kind, self.limit)
		if kind == 2:
			return self.arc(v1[0], v1[1], dx1, -dy1, dx2, -dy2)
		return [(v1[0] + dx1, v1[1] - dy1), (v1[0] + dx2, v1[1] - dy2)]

	def cap(self, v0, v1):
		length = math.hypot(v1[0] - v0[0], v1[1] - v0[1])
		dx1, dy1 = self.w * (v1[1] - v0[1]) / length, self.w * (v1[0] - v0[0]) / length
		if self.cap_type != 2:
			dx2, dy2 = (dy1 * self.sign, dx1 * self.sign) if self.cap_type == 1 else (0, 0)
			return [(v0[0] - dx1 - dx2, v0[1] + dy1 - dy2), (v0[0] + dx1 - dx2, v0[1] - dy1 - dy2)]
		n = int(math.pi / self.da)
		step = math.pi / (n + 1) * self.sign
		start = math.atan2(dy1 * self.sign, -dx1 * self.sign)
		return [(v0[0] - dx1, v0[1] + dy1)] + [(v0[0] + math.cos(start + step * i) * self.w,
			v0[1] + math.sin(start + step * i) * self.w) for i in range(1, n + 1)] + [(v0[0] + dx1, v0[1] - dy1)]


def stroke(points, closed, width, join=0, cap=0, miter=4):
	points = _clean(points, closed)
	if len(points) < 3:
		closed = False
	if len(points) < 2 or width == 0:
		return []
	s = _Stroker(width, join, cap, miter)
	n = len(points)
	if closed:
		left, right = [], []
		for i in range(n):
			left += s.join(points[i - 1], points[i], points[(i + 1) % n])
		for i in range(n - 1, -1, -1):
			right += s.join(points[(i + 1) % n], points[i], points[i - 1])
		return [left, right]
	out = s.cap(points[0], points[1])
	for i in range(1, n - 1):
		out += s.join(points[i - 1], points[i], points[i + 1])
	out += s.cap(points[-1], points[-2])
	for i in range(n - 2, 0, -1):
		out += s.join(points[i + 1], points[i], points[i - 1])
	return [out]


def area(points):
	return sum(a[0] * b[1] - a[1] * b[0] for a, b in zip(points, points[1:] + points[:1])) / 2


def _contour(points, width, join, miter):
	points = _clean(points, True)
	if len(points) < 3 or width == 0:
		return [points]
	s = _Stroker(width if area(points) > 0 else -width, join, 0, miter)
	n = len(points)
	out = []
	for i in range(n):
		out += s.join(points[i - 1], points[i], points[(i + 1) % n])
	return [out]


def shape_polygons(icon, shape, scale):
	"""The polygons a shape fills, in pixels, for \a scale pixels per unit."""
	m = shape.get("matrix") or [1, 0, 0, 1, 0, 0]
	m = [v * scale for v in m]
	transformers = shape.get("transformers") or []
	approximation = 1.0
	open_paths = False
	for t in transformers:
		if t["type"] in ("stroke", "contour"):
			approximation *= max(1.0, abs(t["width"]))
			open_paths = t["type"] == "stroke"
		elif t["type"] == "affine":
			a = t["matrix"]
			approximation *= math.hypot((a[0] + a[2]) * 0.7071, (a[1] + a[3]) * 0.7071)
	size = math.hypot((m[0] + m[2]) * 0.70710678, (m[1] + m[3]) * 0.70710678)
	polygons = []
	for index in shape["paths"]:
		points, closed = flatten(icon["paths"][index], approximation * max(1.0, size))
		if points:
			polygons.append((points, closed or not open_paths))
	for t in transformers:
		result = []
		for points, closed in polygons:
			if t["type"] == "stroke":
				result += [(p, True) for p in stroke(points, closed, t["width"], t["join"], t["cap"], t["miter"])]
			elif t["type"] == "contour":
				result += [(p, True) for p in _contour(points, t["width"], t["join"], t["miter"])]
			elif t["type"] == "affine":
				a = t["matrix"]
				result.append(([(x * a[0] + y * a[2] + a[4], x * a[1] + y * a[3] + a[5]) for x, y in points], closed))
			else:
				a = t["matrix"]
				moved = []
				for x, y in points:
					w = 1 / (x * a[2] + y * a[5] + a[8])
					moved.append((w * (x * a[0] + y * a[3] + a[6]), w * (x * a[1] + y * a[4] + a[7])))
				result.append((moved, closed))
		polygons = result
	out = [[(x * m[0] + y * m[2] + m[4], x * m[1] + y * m[3] + m[5]) for x, y in p] for p, _ in polygons]
	if shape.get("hinting"):
		out = [[(math.floor(x + 0.5), math.floor(y + 0.5)) for x, y in p] for p in out]
	return out


# rasterizer: the exact signed area each edge covers in every pixel

def coverage(polygons, width, height):
	"""Rows of 0..1 coverage with the non-zero winding rule."""
	rows = [None] * height
	for points in polygons:
		for (x0, y0), (x1, y1) in zip(points, points[1:] + points[:1]):
			if y0 == y1:
				continue
			direction = 1.0
			if y0 > y1:
				x0, y0, x1, y1, direction = x1, y1, x0, y0, -1.0
			if y1 <= 0 or y0 >= height:
				continue
			slope = (x1 - x0) / (y1 - y0)
			x = x0
			if y0 < 0:
				x -= y0 * slope
				y0 = 0.0
			for row in range(int(y0), min(height, int(math.ceil(y1)))):
				top, bottom = max(y0, row), min(y1, row + 1)
				d = (bottom - top) * direction
				if d == 0:
					continue
				following = x + slope * (bottom - top)
				line = rows[row]
				if line is None:
					line = rows[row] = [0.0] * (width + 2)
				a, b = (x, following) if x < following else (following, x)
				x = following
				a, b = min(max(a, 0.0), width), min(max(b, 0.0), width)
				first, last = int(a), int(math.ceil(b))
				if last <= first + 1:
					middle = (a + b) / 2 - first
					line[first] += d * (1 - middle)
					line[first + 1] += d * middle
				else:
					# spread over several pixels
					inverse = 1 / (b - a)
					part = 1 - (a - first)
					total = 0.5 * inverse * part * part
					line[first] += d * total
					previous = total
					for column in range(first + 1, last - 1):
						reached = inverse * (column + 0.5 - a)
						line[column] += d * (reached - previous)
						previous = reached
					part = b - (last - 1)
					reached = 1 - 0.5 * inverse * part * part
					line[last - 1] += d * (reached - previous)
					line[last] += d * (1 - reached)
	for y, line in enumerate(rows):
		if line is None:
			continue
		total = 0.0
		for x in range(width):
			total += line[x]
			value = abs(total)
			line[x] = 0.0 if value < 0.002 else 1.0 if value > 0.998 else value
		del line[width:]
	return rows


# styles

def _gradient_table(stops):
	stops = sorted(stops, key=lambda s: s[0])
	colors = [None] * 256
	previous = stops[0]
	index = min(256, int(math.floor(256 * previous[0] + 0.5)))
	for i in range(index):
		colors[i] = previous[1]
	for following in stops[1:]:
		offset = min(255, int(math.floor(255 * following[0] + 0.5)))
		distance = offset - index
		if distance >= 0:
			for i in range(index, offset + 1):
				f = 1 - (offset - i) / (distance + 1.0)
				f = 1.0 if f <= 0 else 1 - 2 * f * f if f < 0.5 else 2 * (1 - f) ** 2
				colors[i] = tuple(int(math.floor(a * f + b * (1 - f) + 0.5)) for a, b in zip(previous[1], following[1]))
			index = offset + 1
		previous = following
	return [c or previous[1] for c in colors]


def _linear(color):
	alpha = color[3] / 255.0
	return (_DIR[color[0]] * alpha, _DIR[color[1]] * alpha, _DIR[color[2]] * alpha, float(color[3]))


def multiply(first, second):
	"""The matrix that applies \a first, then \a second."""
	a, b = first, second
	return [a[0] * b[0] + a[1] * b[2], a[0] * b[1] + a[1] * b[3], a[2] * b[0] + a[3] * b[2],
		a[2] * b[1] + a[3] * b[3], a[4] * b[0] + a[5] * b[2] + b[4], a[4] * b[1] + a[5] * b[3] + b[5]]


def invert(m):
	d = m[0] * m[3] - m[1] * m[2]
	if abs(d) < 1e-12:
		d = 1e-12
	i = [m[3] / d, -m[1] / d, -m[2] / d, m[0] / d]
	return i + [-m[4] * i[0] - m[5] * i[2], -m[4] * i[1] - m[5] * i[3]]


def _painter(style, shape, scale):
	if "color" in style:
		color = _linear(style["color"])
		return lambda x, y: color
	table = [_linear(c) for c in _gradient_table(style["stops"])]
	matrix = multiply(style.get("matrix") or [1, 0, 0, 1, 0, 0], shape.get("matrix") or [1, 0, 0, 1, 0, 0])
	i = invert([v * scale for v in matrix])
	kind = style["gradient"]

	def paint(x, y):
		x, y = x + 0.5, y + 0.5
		u, v = x * i[0] + y * i[2] + i[4], x * i[1] + y * i[3] + i[5]
		if kind == hvif.LINEAR:
			d = (u + 64) * 2
		else:
			if kind == hvif.CIRCULAR:
				d = math.hypot(u, v)
			elif kind == hvif.DIAMOND:
				d = max(abs(u), abs(v))
			elif kind == hvif.CONIC:
				d = abs(math.atan2(v, u)) * 64 / math.pi
			elif kind == hvif.XY:
				d = abs(u) * abs(v) / 64
			else:
				d = math.sqrt(abs(u) * abs(v))
			d *= 4
		return table[max(0, min(255, int(d)))]
	return paint


def _translucent(style):
	return style["color"][3] < 255 if "color" in style else any(c[3] < 255 for _, c in style["stops"])


def render(icon, size):
	"""Rows of (r, g, b, a) pixels, as BIconUtils::GetVectorIcon() leaves them."""
	scale = size / 64.0
	canvas = [[(0.0, 0.0, 0.0, 0.0)] * size for _ in range(size)]
	batch = []

	def commit():
		for y in range(size):
			line = canvas[y]
			covered = [(rows[y], paint) for rows, paint in reversed(batch) if rows[y] is not None]
			if not covered:
				continue
			for x in range(size):
				room, r, g, b, a = 1.0, 0.0, 0.0, 0.0, 0.0
				for row, paint in covered:
					part = row[x]
					if part:
						part = min(part, room)
						c = paint(x, y)
						r += c[0] * part
						g += c[1] * part
						b += c[2] * part
						a += c[3] * part
						room -= part
						if room <= 0:
							break
				if a:
					under = line[x]
					keep = 1 - a / 255.0
					line[x] = (r + under[0] * keep, g + under[1] * keep, b + under[2] * keep, a + under[3] * keep)
		del batch[:]

	for index, shape in enumerate(icon["shapes"]):
		if not hvif.visible(shape, size):
			continue
		style = icon["styles"][shape["style"]]
		if index > 0 and _translucent(style):
			commit()
		batch.append((coverage(shape_polygons(icon, shape, scale), size, size), _painter(style, shape, scale)))
	commit()
	limit = lambda v: _INV[max(0, min(255, int(v + 0.5)))]
	return [[(limit(r), limit(g), limit(b), max(0, min(255, int(a + 0.5)))) if a else (0, 0, 0, 0)
		for r, g, b, a in line] for line in canvas]


def tint(pixels, color):
	"""A symbol in one colour: only its alpha is kept, as Mobile Kit's
	template icons and the skill's SymbolIcon.h do."""
	return [[(color[0], color[1], color[2], p[3]) for p in line] for line in pixels]


def over(pixels, background):
	"""The pixels on an opaque background, as app_server blends them."""
	out = []
	for line in pixels:
		row = []
		for r, g, b, a in line:
			row.append(tuple((c * a + d * (255 - a) + 127) // 255 for c, d in zip((r, g, b), background)))
		out.append(row)
	return out
