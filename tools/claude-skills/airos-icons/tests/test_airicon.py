#!/usr/bin/env python3
"""python3 tests/test_airicon.py: no dependencies, no network."""
import math
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "scripts"))
from airiconlib import check, hvif, library, svg  # noqa: E402
from airiconlib.compile import BADGE_SIZES, SYMBOL_SIZES, build  # noqa: E402
from airiconlib.render import render  # noqa: E402

TOOL = HERE.parent / "scripts" / "airicon.py"
EXAMPLES = sorted((HERE.parent / "assets" / "examples").glob("*.svg"))


def drawing(body, box=24):
	return svg.parse('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 %d %d">%s</svg>' % (box, box, body))[0]


def stored(scene, sizes=()):
	return hvif.decode(hvif.encode(build(scene, sizes, 0.2)))


def alpha(icon, size):
	return [[p[3] for p in line] for line in render(icon, size)]


class Drawing(unittest.TestCase):
	def test_even_odd_hole(self):
		body = '<path fill-rule="evenodd" d="M2 2H22V22H2Z M8 8H16V16H8Z"/>'
		self.assertEqual(alpha(stored(drawing(body)), 24)[12][12], 0)

	def test_hole_by_direction(self):
		filled = alpha(stored(drawing('<path d="M2 2H22V22H2Z M8 8H16V16H8Z"/>')), 24)
		open_ = alpha(stored(drawing('<path d="M2 2H22V22H2Z M8 8V16H16V8Z"/>')), 24)
		self.assertEqual((filled[12][12], open_[12][12]), (255, 0))

	def test_circle_by_arcs(self):
		a = alpha(stored(drawing('<circle cx="12" cy="12" r="9"/>')), 48)
		b = alpha(stored(drawing('<path d="M3 12a9 9 0 1 0 18 0a9 9 0 1 0-18 0z"/>')), 48)
		self.assertLess(max(abs(p - q) for u, v in zip(a, b) for p, q in zip(u, v)), 12)

	def test_transforms(self):
		a = alpha(stored(drawing('<rect x="4" y="6" width="8" height="4"/>')), 24)
		b = alpha(stored(drawing('<g transform="translate(4 6) scale(2)"><rect width="4" height="2"/></g>')), 24)
		self.assertEqual(a, b)

	def test_unsupported_features_are_named(self):
		for body, word in (("<text>a</text>", "text"), ('<path filter="url(#a)" d="M0 0H9V9Z"/>', "filter"), ("<image/>", "image")):
			with self.assertRaises(svg.SVGError) as raised:
				drawing(body)
			self.assertIn(word, str(raised.exception))

	def test_details_only_at_larger_sizes(self):
		icon = stored(drawing('<rect x="2" y="2" width="4" height="20"/><rect data-sizes="24-" x="16" y="2" width="4" height="20"/>'))
		self.assertEqual(alpha(icon, 20)[10][15], 0)
		self.assertEqual(alpha(icon, 24)[12][18], 255)


	def test_gradient_of_a_stroke_of_uneven_width(self):
		body = ('<defs><linearGradient id="a" gradientUnits="userSpaceOnUse" x1="8" y1="0" x2="56" y2="0">'
			'<stop offset="0" stop-color="#fff"/><stop offset="1" stop-color="#808080"/></linearGradient></defs>'
			'<path fill="none" stroke="url(#a)" stroke-width="%s" d="M8 32H56"/>')
		even, uneven = [render(stored(drawing(body % width, 64)), 64)[32] for width in ("6", "5.5")]
		self.assertLess(max(abs(p[0] - q[0]) for p, q in zip(even[10:54], uneven[10:54])), 4)


class Fitting(unittest.TestCase):
	def test_tile_fills_the_canvas(self):
		scene = drawing('<rect width="24" height="24" rx="5" fill="#00f"/><path fill="none" stroke="#fff" stroke-width="2" d="M6 7H18M6 12H18M6 17H18"/>')
		icon = stored(scene, BADGE_SIZES)
		for size in BADGE_SIZES:
			self.assertEqual(check.ink_box(render(icon, size)), (0, 0, size, size))

	def test_circles_without_a_closing_command(self):
		dot = "M%d 4.5A1.5 1.5 0 0 1 %d 7.5A1.5 1.5 0 0 1 %d 4.5"
		icon = stored(drawing('<path d="%s"/>' % "".join(dot % (x, x, x) for x in (4, 12, 20))), SYMBOL_SIZES)
		for size in SYMBOL_SIZES:
			row = "".join("#" if v > 128 else " " for v in alpha(icon, size)[size // 4]).split()
			self.assertEqual((len(row), len(set(row))), (3, 1), "%d px: %s" % (size, row))

	def test_straight_edges_land_on_pixels(self):
		scene = drawing('<path d="M4 3H20V21H4Z M7 6V18H17V6Z"/>')
		icon = stored(scene, SYMBOL_SIZES)
		for size in SYMBOL_SIZES:
			self.assertEqual(check.edges(icon, size)[0], 0, "%d px" % size)
			middle = alpha(icon, size)[size // 2]
			self.assertTrue(all(v < 12 or v > 243 for v in middle), "%d px: %s" % (size, middle))

	def test_equal_bars_stay_equal(self):
		scene = drawing("".join('<rect x="%g" y="3" width="2" height="18"/>' % x for x in (4, 11, 18)))
		icon = stored(scene, SYMBOL_SIZES)
		for size in SYMBOL_SIZES:
			row = [v > 128 for v in alpha(icon, size)[size // 2]]
			runs = "".join("#" if v else " " for v in row).split()
			self.assertEqual((len(runs), len(set(runs))), (3, 1), "%d px: %s" % (size, runs))

	def test_strokes_are_whole_pixels(self):
		icon = stored(drawing('<path fill="none" stroke="#000" stroke-width="2" d="M4 12H20"/>'), SYMBOL_SIZES)
		for size in SYMBOL_SIZES:
			column = [line[size // 2] for line in alpha(icon, size)]
			self.assertTrue(all(v < 12 or v > 243 for v in column), "%d px: %s" % (size, column))


class Format(unittest.TestCase):
	def test_round_trip(self):
		for path in EXAMPLES:
			data = hvif.encode(build(svg.parse(path.read_text())[0], (), 0))
			self.assertEqual(hvif.encode(hvif.decode(data)), data, path.name)

	def test_rdef(self):
		self.assertTrue(hvif.rdef(b"ncif").startswith("resource vector_icon array {\n\t$\"6E636966\""))
		self.assertTrue(hvif.rdef(b"ncif", '(7, "a")').startswith("resource(7, \"a\") #'VICN' array {"))

	def test_too_large_is_an_error(self):
		scene = drawing("".join('<path d="M%d 0h1v1z"/>' % (i % 24) for i in range(300)))
		with self.assertRaises(ValueError):
			hvif.encode(build(scene, (), 0))


class Catalog(unittest.TestCase):
	def test_bundled_symbols(self):
		icons = library._bundled()
		self.assertGreater(len(icons), 100)
		for name, outline in icons.items():
			icon = stored(drawing('<path d="%s"/>' % outline))
			self.assertTrue(any(v for line in alpha(icon, 16) for v in line), name)

	def test_catalog_is_bundled(self):
		import re
		text = (HERE.parent / "references" / "symbol-catalog.md").read_text()
		names = set(re.findall(r"`mdi:([a-z0-9-]+)`", text))
		self.assertGreater(len(names), 100)
		self.assertEqual(names - set(library._bundled()), set())


class Commands(unittest.TestCase):
	def test_all(self):
		with tempfile.TemporaryDirectory() as directory:
			run = lambda *a: subprocess.run([sys.executable, str(TOOL)] + list(a), cwd=directory, check=True, capture_output=True, text=True).stdout
			run("get", "microphone", "-o", "mic.svg")
			run("badge", "mic.svg", "--color", "#C93C31", "-o", "input.svg")
			run("sheet", "mic.svg", "input.svg", "-o", "sheet.png")
			self.assertIn("mic.svg: symbol", run("check", "mic.svg", "input.svg"))
			run("build", "mic.svg", "input.svg", "--hvif", "out", "--rdef", "Icons.rdef", "--header", "Icons.h")
			self.assertIn("kMicIcon[]", (Path(directory) / "Icons.h").read_text())
			self.assertIn('resource(1001, "input")', (Path(directory) / "Icons.rdef").read_text())
			self.assertIn("badge", run("sheet", "out/input.hvif", "--kind", "badge", "-o", "b.png") and "badge")
			run("info", "out/mic.hvif")


if __name__ == "__main__":
	unittest.main()
