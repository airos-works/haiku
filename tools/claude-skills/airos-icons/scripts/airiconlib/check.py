"""Measure the things that make a small icon hard to read."""
import math

from . import hvif
from .fit import _anchors, _constraints
from .render import multiply, over, render, _DIR, _INV, _gradient_table
from .svg import apply

LIGHT, DARK = (216, 216, 216), (53, 53, 53)
	# B_PANEL_BACKGROUND_COLOR of the light and the dark appearance


def scene_at(icon, size):
	"""What the icon draws at one size, as scene items."""
	out = []
	for shape in icon["shapes"]:
		if not hvif.visible(shape, size):
			continue
		matrix = shape.get("matrix") or [1, 0, 0, 1, 0, 0]
		stroke = None
		for t in shape["transformers"]:
			if t["type"] == "affine":
				matrix = multiply(t["matrix"], matrix)
			elif t["type"] == "stroke":
				grow = math.sqrt(abs(matrix[0] * matrix[3] - matrix[1] * matrix[2]))
				stroke = {"width": t["width"] * grow, "join": t["join"], "cap": t["cap"], "miter": t["miter"]}
		contours = [{"closed": icon["paths"][p]["closed"] or not stroke,
			"points": [tuple(apply(matrix, q) for q in point) for point in icon["paths"][p]["points"]]}
			for p in shape["paths"] if len(icon["paths"][p]["points"]) > 1]
		if contours:
			out.append({"contours": contours, "stroke": stroke, "paint": icon["styles"][shape["style"]], "sizes": None, "name": ""})
	return out


def _side(v):
	return abs(v - round(v))


def edges(icon, size):
	"""(blurred, edges, thinnest line, narrowest gap) in pixels at \a size."""
	items = scene_at(icon, size)
	blurred = total = 0
	thin = narrow = None
	for axis in (0, 1):
		anchors = _anchors(items, axis, size / 64.0, 0.0)
		for a in anchors:
			if max(high - low for low, high in a.spans) < 2.5 or a.weight < 0.8:
				continue
			if not a.half and any(b.half > abs(a.at - b.at) + 0.1 and a.meets(b, 0.0) for b in anchors):
				# an end that another line covers
				continue
			total += 1
			if a.half and max(_side(a.at - a.half), _side(a.at + a.half)) > 0.12 or not a.half and _side(a.at) > 0.12:
				blurred += 1
		for a in anchors:
			if a.half:
				thin = min(thin or 99, 2 * a.half)
		for _, _, kind, length, _ in _constraints(anchors, 0.0):
			if kind == "ink":
				thin = min(thin or 99, length)
			else:
				narrow = min(narrow or 99, length)
	return blurred, total, thin, narrow


def luminance(color):
	part = lambda v: v / 12.92 if v <= 0.03928 else ((v + 0.055) / 1.055) ** 2.4
	r, g, b = [part(c / 255.0) for c in color[:3]]
	return 0.2126 * r + 0.7152 * g + 0.0722 * b


def contrast(a, b):
	high, low = sorted((luminance(a), luminance(b)), reverse=True)
	return (high + 0.05) / (low + 0.05)


def ink_box(pixels):
	columns = [x for x in range(len(pixels[0])) if any(line[x][3] > 40 for line in pixels)]
	rows = [y for y, line in enumerate(pixels) if any(p[3] > 40 for p in line)]
	return (columns[0], rows[0], columns[-1] + 1, rows[-1] + 1) if columns else None


def rim_contrast(pixels, background):
	"""The share of the silhouette that stands out from a background, by its
	outline or by what is right behind the outline."""
	size = len(pixels)
	reach = max(1, size // 12)
	blended = over(pixels, background)
	rim = seen = 0
	for y in range(size):
		for x in range(size):
			if pixels[y][x][3] < 200:
				continue
			around = [(x - 1, y), (x + 1, y), (x, y - 1), (x, y + 1)]
			if any(not (0 <= u < size and 0 <= v < size) or pixels[v][u][3] < 100 for u, v in around):
				rim += 1
				near = [(u, v) for u in range(max(0, x - reach), min(size, x + reach + 1))
					for v in range(max(0, y - reach), min(size, y + reach + 1)) if pixels[v][u][3] >= 200]
				seen += max(contrast(blended[v][u], background) for u, v in near) >= 1.6
	return seen / rim if rim else 0.0


def silhouette(icon, kind):
	"""What tells an icon from others at its smallest: of a badge the symbol,
	without the tile."""
	if kind != "badge":
		return render(icon, 16)
	pixels = render(icon, 24)
	face = sum(pixels[12][1][:3])
	# how far each pixel is from the tile's color, without its rim
	apart = [[abs(sum(p[:3]) - face) for p in line[2:-2]] for line in pixels[2:-2]]
	most = max(1, max(max(line) for line in apart))
	return [[(0, 0, 0, 255 * v // most) for v in line] for line in apart]


def likeness(a, b):
	"""How alike two silhouettes are at one size, 0 to 1."""
	low = high = 0
	for p, q in zip(a, b):
		for u, v in zip(p, q):
			low += min(u[3], v[3])
			high += max(u[3], v[3])
	return low / high if high else 1.0


def drawn(value):
	"""What the renderer makes of a color channel: it blends in linear light
	with 8 bits, which leaves 0, 21, 28, 34, 39, 43, 46, 50 ... at the dark end."""
	return _INV[int(_DIR[value] + 0.5)]


def stepped(style):
	"""Does a gradient run through the few values at the dark end?"""
	stops = [c for _, c in style.get("stops", ()) if c[3]]
	for a, b in zip(stops, stops[1:]):
		for channel in range(3):
			low, high = sorted((a[channel], b[channel]))
			if low < 21 and high > 28 and max(max(a[:3]), max(b[:3])) > 110:
				return True
	return False


def paint_color(style):
	return style["color"] if "color" in style else _gradient_table(style["stops"])[128]


def findings(icon, data, kind, sizes):
	"""[(level, text)] with level 'error', 'warning' or 'note'."""
	out = []
	pictures = {size: render(icon, size) for size in sizes}
	for size in sizes:
		blurred, total, thin, narrow = edges(icon, size)
		if kind != "app":
			if blurred and size <= 48:
				out.append(("warning", "%d px: %d of %d straight edges fall between pixels"
					% (size, blurred, total)))
			if thin is not None and thin < 0.9:
				out.append(("warning", "%d px: a line is only %.1f pixels wide" % (size, thin)))
		if narrow is not None and narrow < 0.8 and size <= 24 and kind != "app":
			out.append(("warning", "%d px: a gap of %.1f pixels closes up: open it, or leave the detail out below %d px (data-sizes)"
				% (size, narrow, size + 4)))
	smallest = pictures[min(sizes)]
	if not any(p[3] for line in smallest for p in line):
		return [("error", "nothing is drawn at %d px" % min(sizes))]
	size = max(sizes)
	box = ink_box(pictures[size])
	width, height = (box[2] - box[0]) / size, (box[3] - box[1]) / size
	if kind == "symbol":
		if max(width, height) < 0.49:
			out.append(("warning", "it fills only %d %% of its square: next to others it looks small" % (max(width, height) * 100)))
		drift = max(abs(box[0] + box[2] - size), abs(box[1] + box[3] - size)) / (2.0 * size)
		if drift > 0.07:
			out.append(("warning", "the drawing sits %d %% off center" % (drift * 100)))
		colors = {s["color"][:3] for s in icon["styles"] if "color" in s}
		if len(colors) > 1 or any("stops" in s for s in icon["styles"]):
			out.append(("error", "a symbol has one color (parts may differ in opacity): it is recolored when drawn"))
	elif kind == "badge":
		items = scene_at(icon, size)
		background = paint_color(items[0]["paint"])
		best = max([contrast(paint_color(i["paint"]), background) for i in items[1:]] or [0])
		if best < 3:
			out.append(("warning", "the symbol's contrast with its badge is %.1f:1, it needs 3:1: darken the badge" % best))
	else:
		for name, background in (("light", LIGHT), ("dark", DARK), ("white", (255, 255, 255))):
			share = rim_contrast(pictures[32] if 32 in pictures else render(icon, 32), background)
			if share < 0.6:
				out.append(("warning", "on a %s background only %d %% of the silhouette stands out" % (name, share * 100)))
		for style in icon["styles"]:
			for color in [style["color"]] if "color" in style else [c for _, c in style["stops"]]:
				if 0 < color[3] < 255 and luminance(color) > 0.7:
					out.append(("note", "translucent light colors are drawn darker than in SVG: compare the sheet, not the SVG"))
					break
			else:
				continue
			break
	if any(stepped(s) for s in icon["styles"]):
		out.append(("note", "a gradient shows a step where one of its channels falls below 28: keep that channel above, or equal in both stops"))
	if len(data) > (4096 if kind == "app" else 6144):
		out.append(("warning", "%d bytes: simplify the paths" % len(data)))
	return out
