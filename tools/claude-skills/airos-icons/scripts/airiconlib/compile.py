"""Turn a scene (svg.parse) into an HVIF icon."""
import math

from . import hvif
from .fit import fit, stroke_pixels

BADGE_SIZES = (16, 20, 24, 28, 32, 35, 36, 40, 42, 45, 48, 49, 54, 56, 63, 64)
	# 28, 32 and 36 logical pixels, and the small ones
SYMBOL_SIZES = (16, 20, 24, 28, 30, 32, 36, 40, 42, 48)
	# 16 and 24 logical pixels at 100 to 200 percent


def _at(size, item):
	low, high = item["sizes"] or (None, None)
	return (low is None or size >= low) and (high is None or size <= high)


def bands(sizes):
	"""[(size, first, last)]: a fitted drawing also serves the sizes around
	it; above the last one the original drawing is used (size None)."""
	sizes = sorted(set(sizes))
	out, first = [], None
	for size, following in zip(sizes, sizes[1:] + [None]):
		last = size + 1 if following is None else (size + following) // 2 if following - size > 1 else size
		out.append((size, first, last))
		first = last + 1
	return out + [(None, first, None)]


def _whole_width(width, extent):
	"""A scale that makes a stroke width a whole number and keeps the
	coordinates inside HVIF's range."""
	best = None
	for scale in (1, 2, 3, 1.5, 2.5):
		if extent * scale > 190:
			continue
		error = abs(round(width * scale) - width * scale) / (width * scale)
		if round(width * scale) >= 1 and (best is None or error < best[0] - 0.004):
			best = (error, scale)
	return best[1] if best else 1


class _Builder:
	def __init__(self):
		self.icon = {"styles": [], "paths": [], "shapes": []}

	def _index(self, kind, value):
		items = self.icon[kind]
		if value not in items:
			items.append(value)
		return items.index(value)

	def add(self, contours, paint, stroke, scale, lod):
		"""Contours in units of 1 / scale canvas units."""
		if isinstance(paint, tuple):
			paint = {"color": paint}
		elif scale != 1:
			# the shape's matrix also applies to its gradient
			paint = dict(paint, matrix=[v * scale for v in paint["matrix"]])
		style = self._index("styles", paint)
		paths = [self._index("paths", {"closed": c["closed"], "points": [tuple(tuple(hvif.quantize(v) for v in q) for q in p)
			for p in c["points"]]}) for c in contours]
		shape = {"style": style, "paths": paths, "matrix": None if scale == 1 else [1 / scale, 0, 0, 1 / scale, 0, 0],
			"hinting": False, "lod": lod, "transformers": [stroke] if stroke else []}
		shapes = self.icon["shapes"]
		if stroke and shapes and shapes[-1]["transformers"] == [stroke] and all(
				shapes[-1][key] == shape[key] for key in ("style", "matrix", "lod")):
			# one shape for touching lines: no seams, and translucent ones
			# are not painted twice where they cross
			shapes[-1]["paths"] = shapes[-1]["paths"] + [p for p in paths if p not in shapes[-1]["paths"]]
		else:
			shapes.append(shape)


def _scaled(contours, scale):
	return [{"closed": c["closed"], "points": [tuple((x * scale, y * scale) for x, y in p) for p in c["points"]]}
		for c in contours]


def _emit(builder, item, contours, width, k, lod):
	"""Contours and stroke width in pixels, k pixels per canvas unit."""
	stroke, scale = item["stroke"], 1
	if stroke:
		extent = max(abs(v) for c in contours for p in c["points"] for q in p for v in q) / k
		real = width / k
		if abs(width - round(width)) < 1e-6 and k != 1:
			# whole pixels: draw in quarter (or half) pixels
			scale = next((s * k for s in (4, 2, 1) if extent * k * s <= 190), 1)
		else:
			scale = _whole_width(real, extent)
		stroke = {"type": "stroke", "width": max(1, int(round(real * scale))), "join": stroke["join"],
			"cap": stroke["cap"], "miter": stroke["miter"]}
	builder.add(_scaled(contours, scale / k), item["paint"], stroke, scale, lod)


def _same(a, b, k):
	return all(abs(u - v) * k < 0.02 for c, d in zip(a, b) for p, q in zip(c["points"], d["points"])
		for r, s in zip(p, q) for u, v in zip(r, s))


def build(scene, sizes=(), bias=0.0):
	"""The icon; \a sizes are the pixel sizes that get a drawing of their own."""
	builder = _Builder()
	plan = bands(sizes) if sizes else [(None, None, None)]
	fitted = {}
	for size, first, last in plan:
		if size:
			items = [i for i in scene if _at(size, i)]
			fitted[size] = dict(zip([id(i) for i in items], fit(items, size, bias)))
	for item in scene:
		runs = []
		low, high = item["sizes"] or (None, None)
		for size, first, last in plan:
			if size and not _at(size, item):
				continue
			first = low if first is None or (low is not None and low > first) else first
			last = high if last is None or (high is not None and high < last) else last
			if first is not None and last is not None and first > last:
				continue
			k = size / 64.0 if size else 1.0
			if size:
				contours, width = fitted[size][id(item)]
			else:
				contours, width = item["contours"], item["stroke"]["width"] if item["stroke"] else None
			unit = _scaled(contours, 1 / k)
			if runs and not item["stroke"] and _same(runs[-1][5], unit, 1.0):
				runs[-1][4] = last
			else:
				runs.append([contours, width, k, first, last, unit])
		for contours, width, k, first, last, _ in runs:
			_emit(builder, item, contours, width, k, hvif.lod(first, last))
	return builder.icon
