"""Fit a drawing to the pixel grid of one size, as font hinting does.

Upright and level edges, the sides of round shapes and the center lines of
strokes are collected per axis. Each gets a whole pixel position (a stroke of
odd width sits on half pixels) such that strokes that were equally wide stay
equally wide, gaps do not close, equal gaps stay equal and a symmetric drawing
stays symmetric. Everything between two of these positions moves along in
proportion.
"""
import itertools
import math

from .render import flatten
from .svg import segments

FLAT = 0.012
	# how far from level an edge may be, per pixel of length


class _Anchor:
	"""A coordinate to align: an edge of a fill (half == 0) or a stroke's
	center line with half its width."""
	def __init__(self, at, half, new_half, ink, span, weight):
		self.at, self.half, self.new_half = at, half, new_half
		self.starts = ink in ("start", "both")
		self.ends = ink in ("end", "both")
		self.spans = [span]
		self.weight = weight
		self.pinned = False
		self.lattice = 0.5 if half and int(round(new_half * 2)) % 2 else 0.0

	def absorb(self, other):
		self.starts |= other.starts
		self.ends |= other.ends
		self.spans += other.spans
		self.weight = max(self.weight, other.weight)

	def candidates(self, spread=1):
		if self.pinned:
			return [self.at]
		base = math.floor(self.at - self.lattice + 0.5) + self.lattice
		return sorted((base + d for d in range(-spread, spread + 1)), key=lambda q: abs(q - self.at))

	def meets(self, other, slack):
		return any(a0 < b1 + slack and b0 < a1 + slack for a0, a1 in self.spans for b0, b1 in other.spans)


def _winding(polygons, x, y):
	total = 0
	for polygon in polygons:
		for (x0, y0), (x1, y1) in zip(polygon, polygon[1:] + polygon[:1]):
			if (y0 > y) != (y1 > y) and x < x0 + (y - y0) * (x1 - x0) / (y1 - y0):
				total += 1 if y1 > y0 else -1
	return total


def stroke_pixels(width, bias=0.0):
	return max(1, int(math.floor(width + bias + 0.5)))


def _anchors(items, axis, k, bias):
	other = 1 - axis
	found = []
	for item in items:
		stroke = item["stroke"]
		half = stroke["width"] * k / 2 if stroke else 0.0
		new_half = stroke_pixels(half * 2, bias) / 2 if stroke else 0.0
		polygons = [] if stroke else [[(x * k, y * k) for x, y in flatten(c, 4)[0]] for c in item["contours"]]

		def ink(at, cross):
			if stroke:
				return "both"
			points = [[at - 0.15, cross], [at + 0.15, cross]]
			before, after = [bool(_winding(polygons, *(p if axis == 0 else p[::-1]))) for p in points]
			return None if before == after else "start" if after else "end"

		def add(at, low, high, weight):
			kind = ink(at, (low + high) / 2)
			if kind:
				found.append(_Anchor(at, half, new_half, kind, (low, high), weight))
		for contour in item["contours"]:
			pieces = segments(contour)
			for p0, h0, h1, p1 in pieces:
				a0, a1 = p0[axis] * k, p1[axis] * k
				b0, b1 = sorted((p0[other] * k, p1[other] * k))
				if p0 == h0 and h1 == p1 and b1 - b0 >= 0.9 and abs(a1 - a0) <= FLAT * (b1 - b0) + 0.02:
					add((a0 + a1) / 2, b0, b1, 1.0)
			for i, (p, incoming, outgoing) in enumerate(contour["points"]):
				# the side of a round shape: level handles, and a turn
				if p == incoming or p == outgoing:
					continue
				at = p[axis] * k
				d0, d1 = incoming[axis] * k - at, outgoing[axis] * k - at
				reach = min(abs(incoming[other] - p[other]), abs(outgoing[other] - p[other])) * k
				if max(abs(d0), abs(d1)) > 0.05 * max(reach, 0.5) or reach < 0.35:
					continue
				before = pieces[i - 1][0][axis] * k if i or contour["closed"] else at
				after = pieces[i][3][axis] * k if i < len(pieces) else at
				if (before - at) * (after - at) >= -1e-6 and (before != at or after != at):
					b = p[other] * k
					# just inside the curve's own height, where it is still level
					add(at, b - reach * 0.6, b + reach * 0.6, 0.7)
			if stroke and not contour["closed"]:
				# where a line ends
				for p, towards in ((pieces[0][0], pieces[0][1:]), (pieces[-1][3], pieces[-1][2::-1])):
					q = next((t for t in towards if t != p), p)
					along = abs(q[axis] - p[axis])
					across = abs(q[other] - p[other])
					if along > across * 20:
						b = p[other] * k
						if stroke["cap"] == 2:
							found.append(_Anchor(p[axis] * k, half, new_half, "both", (b - half, b + half), 0.6))
						elif stroke["cap"] == 0:
							found.append(_Anchor(p[axis] * k, 0.0, 0.0, "start" if q[axis] > p[axis] else "end", (b - half, b + half), 0.9))
	found.sort(key=lambda a: (a.at, a.half))
	merged = []
	for anchor in found:
		same = [m for m in merged[-4:] if abs(m.at - anchor.at) < 0.06 and abs(m.half - anchor.half) < 0.02]
		if same:
			same[0].absorb(anchor)
		else:
			merged.append(anchor)
	return merged


def _constraints(anchors, bias):
	"""(i, j, kind, original, target): widths to keep and gaps to keep open."""
	out, widths = [], []
	for i, a in enumerate(anchors):
		if a.starts and not a.half:
			for j in range(i + 1, len(anchors)):
				b = anchors[j]
				if not b.half and b.ends and b.at - a.at > 0.3 and a.meets(b, 0.0):
					out.append([i, j, "ink", b.at - a.at, 0])
					widths.append(b.at - a.at)
					break
		if a.ends or a.half:
			for j in range(i + 1, len(anchors)):
				b = anchors[j]
				gap = b.at - b.half - a.at - a.half
				if (b.starts or b.half) and gap > 0.25 and a.meets(b, 0.3):
					out.append([i, j, "gap", gap, gap])
					break
	thin = sorted(w for w in widths if w < 4.5)
	usual = thin[len(thin) // 2] if thin else 0
	for c in out:
		if c[2] == "ink":
			width = usual if usual and abs(c[3] - usual) < 0.22 * usual + 0.08 else c[3]
			c[4] = stroke_pixels(width, bias) if width < 4.5 else width
	return out


def _rounds(items, k):
	"""The boxes of circular contours, which must stay circles, and of square
	ones with round parts, which should stay square; with the weight of that."""
	out = []
	for item in items:
		for contour in item["contours"]:
			points = [p[0] for p in contour["points"]]
			curved = sum(p[0] != p[1] or p[0] != p[2] for p in contour["points"])
			if not contour["closed"] or curved * 2 < len(points):
				continue
			(x0, x1), (y0, y1) = [(min(p[i] for p in points) * k, max(p[i] for p in points) * k) for i in (0, 1)]
			if abs((x1 - x0) - (y1 - y0)) < 0.12:
				straight = any(p0 == h0 and h1 == p1 for p0, h0, h1, p1 in segments(contour))
				out.append(((x0, x1), (y0, y1), 1 if straight else 9))
	return out


def _solve(anchors, bias, spans=()):
	"""(cost, positions) for the anchors. \a spans are (low, high, length, weight)
	that the other axis has already settled for circles."""
	if not anchors:
		return 0.0, []
	constraints = _constraints(anchors, bias)
	nearest = lambda at: min(range(len(anchors)), key=lambda i: abs(anchors[i].at - at))
	circles = []
	for low, high, length, weight in spans:
		i, j = nearest(low), nearest(high)
		if i != j and abs(anchors[i].at - low) < 0.1 and abs(anchors[j].at - high) < 0.1:
			circles.append((i, j, length, weight))
	groups = {}
	for c in constraints:
		if c[2] == "gap":
			for key in groups:
				if abs(key - c[3]) < 0.05 * key + 0.04:
					groups[key].append(c)
					break
			else:
				groups[c[3]] = [c]
	groups = [g for g in groups.values() if len(g) > 1]

	def cost(q):
		total = sum((1000 if a.pinned else a.weight) * (v - a.at) ** 2 for a, v in zip(anchors, q))
		for i, j, kind, original, target in constraints:
			a, b = anchors[i], anchors[j]
			size = q[j] - b.new_half - q[i] - a.new_half
			if kind == "ink":
				total += (7 if original < 4.5 else 2) * (size - target) ** 2 + (100 if size < 1 else 0)
			else:
				total += 1.2 * (size - target) ** 2 + (30 * (1 - size) if size < 1 and original > 0.45 else 0)
		for group in groups:
			sizes = [q[j] - anchors[j].new_half - q[i] - anchors[i].new_half for i, j, _, _, _ in group]
			total += 6 * (max(sizes) - min(sizes)) ** 2
		for i, j, length, weight in circles:
			total += weight * (q[j] - q[i] - length) ** 2
		for i in range(1, len(q)):
			if anchors[i].at - anchors[i - 1].at > 0.3 and q[i] < q[i - 1]:
				total += 200
		return total

	def search(free, build):
		"""The best assignment of the free anchors' candidates."""
		options = [anchors[i].candidates() for i in free]
		if math.prod(len(o) for o in options) <= 6561:
			return min(((cost(build(v)), v) for v in itertools.product(*options)))
		values = [o[0] for o in options]
		best = cost(build(values))
		while True:
			improved = False
			for i in range(len(free)):
				for j in range(i, min(len(free), i + 3)):
					for a in options[i]:
						for b in options[j] if j != i else (None,):
							trial = list(values)
							trial[i] = a
							if b is not None:
								trial[j] = b
							value = cost(build(trial))
							if value < best - 1e-9:
								best, values, improved = value, trial, True
			if not improved:
				return best, tuple(values)

	# mirrored drawings: solve one half and mirror it
	count = len(anchors)
	low = min(a.at - a.half for a in anchors)
	high = max(a.at + a.half for a in anchors)
	middle = (low + high) / 2
	mirrored = all(abs(anchors[i].at + anchors[count - 1 - i].at - 2 * middle) < 0.08
		and abs(anchors[i].half - anchors[count - 1 - i].half) < 0.02 for i in range(count))
	if not mirrored:
		return search(range(count), lambda v: v)
	results = []
	for doubled in sorted(range(int(math.floor(2 * middle)) - 1, int(math.ceil(2 * middle)) + 2),
			key=lambda d: abs(d - 2 * middle)):
		center = doubled / 2.0
		if count % 2 and (center - anchors[count // 2].lattice) % 1:
			continue

		def build(v, center=center):
			return list(v) + ([center] if count % 2 else []) + [2 * center - q for q in reversed(v)]
		value, half = search(range(count // 2), build)
		results.append((value + 0.4 * abs(center - middle), build(half)))
	# equal lines count for more than perfect symmetry: three lines of one
	# pixel can't be centered on an even height
	if not results or min(results)[0] > 2:
		value, values = search(range(count), lambda v: v)
		results.append((value + 2, values))
	return min(results, key=lambda r: r[0])


def _mapping(knots):
	"""The function that moves a coordinate along with the aligned ones.
	\a knots are (old, new, weight): where two contradict each other the
	heavier one stays."""
	kept = []
	for at, to, _ in sorted(set(knots), key=lambda k: -k[2]):
		if all(abs(at - a) >= 0.02 and (at - a) * (to - q) >= 0 for a, q in kept):
			kept.append((at, to))
	kept.sort()

	def move(v):
		if not kept:
			return v
		if v <= kept[0][0]:
			return v + kept[0][1] - kept[0][0]
		for (a, qa), (b, qb) in zip(kept, kept[1:]):
			if v <= b:
				return qa + (v - a) * (qb - qa) / (b - a)
		return v + kept[-1][1] - kept[-1][0]
	return move


def fit(items, size, bias=0.0):
	"""The items' contours in pixels of \a size, aligned; with the new stroke
	widths. Returns [(contours, stroke width in pixels or None)]."""
	k = size / 64.0
	rounds = _rounds(items, k)
	axes = [_anchors(items, axis, k, bias) for axis in (0, 1)]
	for anchor in axes[0] + axes[1]:
		# a tile keeps filling the canvas
		anchor.pinned = not anchor.half and (abs(anchor.at) < 0.02 or abs(anchor.at - size) < 0.02)
	best = None
	# circles tie the axes together: let each one lead once
	for lead in (0, 1) if rounds else (0,):
		solved = [None, None]
		value = 0.0
		spans = ()
		for axis in (lead, 1 - lead):
			cost, solved[axis] = _solve(axes[axis], bias, spans)
			value += cost
			at = [a.at for a in axes[axis]]
			spans = []
			for r in rounds:
				ends = [[q for a, q in zip(at, solved[axis]) if abs(a - e) < 0.1] for e in r[axis]]
				if ends[0] and ends[1]:
					spans.append(r[1 - axis] + (ends[1][0] - ends[0][0], r[2]))
		if best is None or value < best[0]:
			best = (value, solved)
	moves = []
	for anchors, solved in zip(axes, best[1]):
		lines = [(a, q) for a, q in zip(anchors, solved) if a.half]
		edges = [(a.at, q, a.weight) for a, q in zip(anchors, solved) if not a.half]
		# fills follow the outer sides of strokes, strokes their center lines
		for_fill = edges + [(a.at + s * a.half, q + s * a.new_half, a.weight) for a, q in lines for s in (-1, 1)
			if all(abs(a.at + s * a.half - e[0]) > 0.3 for e in edges)]
		for_line = [(a.at, q, a.weight + 1) for a, q in lines] + [e for e in edges
			if all(abs(e[0] - a.at) > a.half + 0.3 for a, _ in lines)]
		moves.append((_mapping(for_fill), _mapping(for_line)))
	out = []
	for item in items:
		which = 1 if item["stroke"] else 0
		mx, my = moves[0][which], moves[1][which]
		contours = [{"closed": c["closed"], "points": [tuple((mx(x * k), my(y * k)) for x, y in p) for p in c["points"]]}
			for c in item["contours"]]
		out.append((contours, stroke_pixels(item["stroke"]["width"] * k, bias) if item["stroke"] else None))
	return out
