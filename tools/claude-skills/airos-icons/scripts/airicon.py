#!/usr/bin/env python3
"""Make air/OS icons: SVG drawings in, HVIF vector icons, previews and checks out.

  airicon.py find microphone -o found.png      search the symbol library
  airicon.py get microphone -o icons/mic.svg   start from a library symbol
  airicon.py badge microphone --color '#E8483C' -o icons/input.svg
  airicon.py sheet icons/*.svg -o sheet.png    every size and scale, light and dark
  airicon.py check icons/*.svg                 what will be hard to read
  airicon.py build icons/*.svg --hvif out/ --rdef Icons.rdef --header IconData.h
  airicon.py info icon.hvif

Needs Python 3 only. See references/pipeline.md.
"""
import argparse
import os
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from airiconlib import check, hvif, library, png, svg  # noqa: E402
from airiconlib.compile import BADGE_SIZES, SYMBOL_SIZES, build  # noqa: E402
from airiconlib.render import over, render, tint  # noqa: E402

SCALES = (1, 1.25, 1.5, 1.75, 2, 2.5, 3)
WEIGHTS = {"light": -0.15, "regular": 0.2, "bold": 0.7}
LIGHT, DARK, SELECTED = check.LIGHT, check.DARK, (102, 152, 203)
INK_ON_LIGHT, INK_ON_DARK = (0, 0, 0), (216, 216, 216)


class Artwork:
	"""An icon from an .svg drawing or an .hvif file."""
	def __init__(self, path, options):
		self.path = Path(path)
		self.name = self.path.stem
		if self.path.suffix == ".hvif":
			self.data = self.path.read_bytes()
			self.icon = hvif.decode(self.data)
			colors = {s["color"][:3] for s in self.icon["styles"] if "color" in s}
			plain = len(colors) == 1 and not any("stops" in s for s in self.icon["styles"])
			self.kind = options.kind or ("symbol" if plain else "app")
			return
		scene, attributes = svg.parse(self.path.read_text())
		paints = {str(i["paint"][:3]) if isinstance(i["paint"], tuple) else "gradient" for i in scene}
		self.kind = options.kind or attributes.get("data-kind") or ("symbol" if paints <= {"(0, 0, 0)"} else "app")
		if self.kind not in ("symbol", "badge", "app"):
			raise svg.SVGError("data-kind is '%s': use symbol, badge or app" % self.kind)
		wanted = getattr(options, "sizes", None) or attributes.get("data-fit")
		if wanted:
			sizes = () if wanted == "none" else tuple(int(s) for s in re.split(r"[\s,]+", wanted.strip()))
		elif self.kind == "app":
			sizes = ()
		elif self.kind == "badge":
			sizes = BADGE_SIZES
		else:
			sizes = SYMBOL_SIZES
		weight = getattr(options, "weight", None) or attributes.get("data-weight") or "regular"
		if weight not in WEIGHTS:
			raise svg.SVGError("data-weight is '%s': use light, regular or bold" % weight)
		self.data = hvif.encode(build(scene, sizes, WEIGHTS[weight]))
		# preview what was stored, not what was meant
		self.icon = hvif.decode(self.data)

	def picture(self, size, background, ink):
		pixels = render(self.icon, size)
		return over(tint(pixels, ink) if self.kind == "symbol" else pixels, background)


def load(options):
	out, failed = [], False
	for path in options.files:
		try:
			out.append(Artwork(path, options))
		except (OSError, ValueError) as error:
			print("%s: error: %s" % (path, error), file=sys.stderr)
			failed = True
	if failed or not out:
		sys.exit(1)
	return out


def grounds(kind):
	out = [("LIGHT", LIGHT, INK_ON_LIGHT), ("DARK", DARK, INK_ON_DARK)]
	return out + ([("SELECTED", SELECTED, INK_ON_LIGHT)] if kind == "symbol" else [("WHITE", (255, 255, 255), INK_ON_LIGHT)])


def logical_sizes(options, kind):
	if options.logical:
		return [int(v) for v in options.logical.split(",")]
	return {"symbol": [16, 24], "badge": [28, 32, 36], "app": [16, 32, 48]}[kind]


def command_sheet(options):
	icons = load(options)
	if options.set or len(icons) > 8:
		return set_sheet(icons, options)
	blocks = []
	for art in icons:
		sizes = logical_sizes(options, art.kind)
		rows = [[int(s * f + 0.5) for f in SCALES if s * f <= 144] for s in sizes]
		zoomed = [int(sizes[0] * f + 0.5) for f in SCALES[:5]]
		zoom = max(2, min(8, 660 // sum(zoomed)))
		width = max([sum(r) + 12 * len(r) for r in rows]) + 24
		height = sum(max(r) + 20 for r in rows)
		large = sum(s * zoom + 12 for s in zoomed) + 12
		blocks.append((art, rows, zoomed, zoom, width, height, large))
	canvas = png.Canvas(max(max(b[6], b[4] * 3) for b in blocks) + 8, sum(b[5] + 2 * b[2][-1] * b[3] + 74 for b in blocks), (250, 250, 250))
	y = 4
	for art, rows, zoomed, zoom, width, height, large in blocks:
		canvas.text(6, y, "%s  %s  %d BYTES" % (art.name, art.kind, len(art.data)))
		y += 12
		for index, (label, ground, ink) in enumerate(grounds(art.kind)):
			x0 = index * width
			canvas.fill(x0, y, width - 4, height, ground)
			top = y
			for row, logical in zip(rows, logical_sizes(options, art.kind)):
				x = x0 + 8
				for size in row:
					canvas.draw(x, top + 14, art.picture(size, ground, ink))
					canvas.text(x, top + 4, str(size), (120, 120, 120))
					x += size + 12
				top += max(row) + 20
		y += height + 6
		for label, ground, ink in grounds(art.kind)[:2]:
			canvas.fill(0, y, large, zoomed[-1] * zoom + 20, ground)
			x = 8
			for size, scale in zip(zoomed, SCALES):
				canvas.text(x, y + 4, "%d PX (%d%%)" % (size, scale * 100), (120, 120, 120))
				canvas.draw(x, y + 14, art.picture(size, ground, ink), zoom)
				x += size * zoom + 12
			y += zoomed[-1] * zoom + 24
		y += 8
	canvas.save(options.output)
	print("%s: %d x %d, %d icon(s)" % (options.output, canvas.width, canvas.height, len(icons)))


def set_sheet(icons, options):
	"""All icons side by side, to compare weight, size and meaning."""
	first = logical_sizes(options, icons[0].kind)[0]
	below = [int(s) for s in options.logical.split(",")] if options.logical and "," in options.logical else [first, int(first * 1.5)]
	large = max(below[-1], first * 2)
	zoom = 2 if large <= 48 else 1
	cell = max(large * zoom + 12, sum(below) + 10 * len(below) + 6, 96)
	columns = max(1, min(len(icons), 1180 // cell))
	height = large * zoom + max(below) + 34
	lines = (len(icons) + columns - 1) // columns
	canvas = png.Canvas(columns * cell, lines * height * 2, (250, 250, 250))
	for half, (label, ground, ink) in enumerate(grounds("symbol")[:2]):
		canvas.fill(0, half * lines * height, canvas.width, lines * height, ground)
		for index, art in enumerate(icons):
			x = index % columns * cell + 6
			y = (index // columns + half * lines) * height + 4
			canvas.draw(x, y, art.picture(large, ground, ink), zoom)
			top, left = y + large * zoom + 6, x
			for size in below:
				canvas.draw(left, top, art.picture(size, ground, ink))
				left += size + 10
			canvas.text(x, top + max(below) + 4, art.name[:(cell - 8) // 6], (110, 110, 110) if half == 0 else (170, 170, 170))
	canvas.save(options.output)
	print("%s: %d x %d, %d icons at %s px" % (options.output, canvas.width, canvas.height, len(icons), ", ".join(str(s) for s in [large] + below)))


def command_check(options):
	icons = load(options)
	worst = 0
	for art in icons:
		logical = logical_sizes(options, art.kind)
		sizes = sorted({int(s * f + 0.5) for s in logical for f in SCALES[:5]})
		found = check.findings(art.icon, art.data, art.kind, sizes)
		problems = [f for f in found if f[0] != "note"]
		print("%s: %s, %d bytes, %s" % (art.path, art.kind, len(art.data), "%d problem(s)" % len(problems) if problems else "ok"))
		for level, text in found:
			print("  %s: %s" % (level, text))
			worst = max(worst, {"note": 0, "warning": 1, "error": 2}[level])
	symbols = [(a, check.silhouette(a.icon, a.kind)) for a in icons if a.kind != "app"]
	for i, (a, first) in enumerate(symbols):
		for b, second in symbols[i + 1:]:
			if a.kind != b.kind:
				continue
			alike = check.likeness(first, second)
			if a.data == b.data:
				print("  warning: %s and %s are the same picture" % (a.name, b.name))
				worst = max(worst, 1)
			elif alike > 0.82:
				print("  warning: %s and %s are %d %% alike when small: tell them apart by shape" % (a.name, b.name, alike * 100))
				worst = max(worst, 1)
	sys.exit(1 if worst == 2 or worst and options.strict else 0)


def identifier(name):
	return "".join(p[:1].upper() + p[1:] for p in re.split(r"[^A-Za-z0-9]+", name) if p)


def relative(argument):
	"""Absolute paths don't belong into a file that is committed."""
	return os.path.relpath(argument) if os.path.isabs(argument) else argument


def command_build(options):
	icons = load(options)
	if not (options.hvif or options.rdef or options.header):
		sys.exit("say what to write: --hvif DIRECTORY, --rdef FILE or --header FILE")
	if options.hvif:
		directory = Path(options.hvif)
		directory.mkdir(parents=True, exist_ok=True)
		for art in icons:
			(directory / (art.name + ".hvif")).write_bytes(art.data)
	# what to run after a change, from the directory of the generated file
	command = " ".join(["airicon.py"] + [relative(a) for a in sys.argv[1:]])
	note = "// Made from the SVG drawings by\n//\t%s\n// Do not edit.\n" % command
	if options.rdef:
		out = [note]
		number = options.first_id
		for art in icons:
			if art.kind == "app" and len(icons) == 1:
				out.append(hvif.rdef(art.data))
			else:
				out.append(hvif.rdef(art.data, '(%d, "%s")' % (number, art.name)))
				number += 1
				if art.kind == "app":
					print("%s: a numbered resource like the others. For the program's own icon build it alone." % art.name)
		Path(options.rdef).write_text("\n".join(out))
	if options.header:
		Path(options.header).write_text(note + "\n" + hvif.header([(identifier(a.name), a.data) for a in icons]))
	for art in icons:
		print("%s: %s, %d bytes" % (art.name, art.kind, len(art.data)))


SYMBOL = """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" data-kind="symbol">
	<!-- %s: Material Design Icons %s (Pictogrammers), Apache License 2.0 -->
	<path d="%s"/>
</svg>
"""
BADGE = """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64" data-kind="badge">
	<defs>
		<linearGradient id="face" x1="0" y1="0" x2="0" y2="1">
			<stop offset="0" stop-color="%s"/>
			<stop offset="1" stop-color="%s"/>
		</linearGradient>
	</defs>
	<rect width="64" height="64" rx="15" fill="url(#face)"/>
	<!-- %s -->
	<g transform="translate(%g %g) scale(%g)" fill="%s">
%s
	</g>
</svg>
"""


def write(options, text):
	if options.output:
		Path(options.output).parent.mkdir(parents=True, exist_ok=True)
		Path(options.output).write_text(text)
		print("wrote %s" % options.output)
	else:
		print(text, end="")


def command_find(options):
	names = library.find(options.words)
	if not names:
		sys.exit("nothing found: try another word for the thing or the action")
	print("%d found: %s" % (len(names), ", ".join(names[:options.limit])))
	if options.output:
		class Found(Artwork):
			def __init__(self, name):
				self.name, self.kind = name, "symbol"
				scene, _ = svg.parse(SYMBOL % (name, library.VERSION, library.outline(name)))
				self.data = hvif.encode(build(scene, (16, 24, 32), WEIGHTS["regular"]))
				self.icon = hvif.decode(self.data)
		options.logical = None
		set_sheet([Found(n) for n in names[:options.limit]], options)


def command_get(options):
	write(options, SYMBOL % (options.name, library.VERSION, library.outline(options.name)))


def command_badge(options):
	r, g, b, _ = svg.color(options.color)
	# the renderer knows only a few dark values (check.steps()): a dark channel
	# keeps its value from top to bottom
	r, g, b = [c if c >= 48 else check.drawn(c) for c in (r, g, b)]
	lighter = "#%02x%02x%02x" % tuple(int(c + (255 - c) * 0.16 + 0.5) if c >= 48 else c for c in (r, g, b))
	if options.name.endswith(".svg"):
		text = Path(options.name).read_text()
		body = re.sub(r"(?s)^.*?<svg[^>]*>|</svg>\s*$", "", text).strip("\n")
		box = re.search(r'viewBox="([^"]+)"', text)
		unit = float(box.group(1).split()[2]) if box else 24.0
		note = Path(options.name).name
	else:
		body = '\t\t<path d="%s"/>' % library.outline(options.name)
		unit, note = 24.0, "%s: Material Design Icons %s (Pictogrammers), Apache License 2.0" % (options.name, library.VERSION)
	size = 64 * options.share
	write(options, BADGE % (lighter, "#%02x%02x%02x" % (r, g, b), note, (64 - size) / 2, (64 - size) / 2, size / unit, options.ink, body))


def command_info(options):
	options.kind = None
	for art in load(options):
		icon = art.icon
		print("%s: %s, %d bytes, %d styles, %d paths, %d shapes" % (art.path, art.kind, len(art.data),
			len(icon["styles"]), len(icon["paths"]), len(icon["shapes"])))
		for i, shape in enumerate(icon["shapes"]):
			style = icon["styles"][shape["style"]]
			paint = "#%02x%02x%02x/%d" % style["color"] if "color" in style else "gradient %d, %d stops" % (style["gradient"], len(style["stops"]))
			where = "every size" if not shape["lod"] else "%d-%s px" % (shape["lod"][0] + 1 if shape["lod"][0] else 0,
				"" if shape["lod"][1] == 255 else shape["lod"][1])
			lines = ", ".join("%s %g" % (t["type"], t.get("width", 0)) for t in shape["transformers"]) or "fill"
			print("  %2d  %-24s %-14s %s  %d points" % (i, paint, where, lines, sum(len(icon["paths"][p]["points"]) for p in shape["paths"])))


def main():
	parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
	commands = parser.add_subparsers(dest="command", required=True)

	def command(name, function, text, files=True):
		p = commands.add_parser(name, help=text, description=text)
		p.set_defaults(function=function)
		if files:
			p.add_argument("files", nargs="+", help=".svg drawings or .hvif icons")
			p.add_argument("--kind", choices=("symbol", "badge", "app"), help="overrides data-kind")
			p.add_argument("--sizes", help="pixel sizes to fit, such as 16,20,24, or none (overrides data-fit)")
			p.add_argument("--weight", choices=tuple(WEIGHTS), help="line weight when fitting (overrides data-weight)")
		return p
	p = command("sheet", command_sheet, "a picture of the icons at every size and scale")
	p.add_argument("-o", "--output", required=True)
	p.add_argument("--logical", help="logical sizes the program draws, such as 16,24")
	p.add_argument("--set", action="store_true", help="all icons side by side (always so for more than 8)")
	p = command("check", command_check, "measure blurred edges, thin lines, contrast and look-alikes")
	p.add_argument("--logical")
	p.add_argument("--strict", action="store_true", help="fail on warnings too")
	p = command("build", command_build, "write HVIF files, a resource file or a C header")
	p.add_argument("--hvif", metavar="DIRECTORY")
	p.add_argument("--rdef", metavar="FILE")
	p.add_argument("--header", metavar="FILE")
	p.add_argument("--first-id", type=int, default=1000, help="resource number of the first icon (1000)")
	p = command("info", command_info, "what an icon consists of")
	p = command("find", command_find, "search the symbol library", files=False)
	p.add_argument("words", nargs="+")
	p.add_argument("-o", "--output", help="also draw what was found")
	p.add_argument("--limit", type=int, default=30)
	p = command("get", command_get, "a library symbol as an SVG drawing", files=False)
	p.add_argument("name")
	p.add_argument("-o", "--output")
	p = command("badge", command_badge, "a symbol on a colored tile", files=False)
	p.add_argument("name", help="library name or .svg symbol")
	p.add_argument("--color", required=True)
	p.add_argument("--ink", default="#ffffff")
	p.add_argument("--share", type=float, default=0.75, help="the symbol's part of the tile (0.75)")
	p.add_argument("-o", "--output")
	options = parser.parse_args()
	try:
		options.function(options)
	except (OSError, ValueError) as error:
		sys.exit("error: %s" % error)


if __name__ == "__main__":
	main()
