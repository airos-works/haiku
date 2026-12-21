"""Pictures as rows of (r, g, b) or (r, g, b, a) tuples: PNG files and a
small bitmap font for captions."""
import struct
import zlib


def write(path, pixels):
	channels = len(pixels[0][0])
	raw = b"".join(b"\0" + bytes(c for p in line for c in p) for line in pixels)

	def chunk(kind, data):
		return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
	with open(path, "wb") as out:
		out.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", len(pixels[0]), len(pixels), 8,
			6 if channels == 4 else 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


# 5 x 7 capitals, digits and signs: five columns, bit 0 at the top
_FONT = {c: [int(v[i:i + 2], 16) for i in range(0, 10, 2)] for c, v in (item.split(":") for item in """
0:3E5149453E 1:00427F4000 2:4261514946 3:2141454B31 4:1814127F10 5:2745454539 6:3C4A494930 7:0171090503 8:3649494936
9:064949291E A:7E1111117E B:7F49494936 C:3E41414122 D:7F4141221C E:7F49494941 F:7F09090901 G:3E4149497A H:7F0808087F
I:00417F4100 J:2040413F01 K:7F08142241 L:7F40404040 M:7F020C027F N:7F0408107F O:3E4141413E P:7F09090906 Q:3E4151215E
R:7F09192946 S:4649494931 T:01017F0101 U:3F4040403F V:1F2040201F W:3F4038403F X:6314081463 Y:0708700807 Z:6151494543
%:2313086462 .:0060600000 -:0808080808 _:4040404040 /:2010080402 +:08083E0808 (:001C224100 ):0041221C00 =:1414141414
""".split())}
_FONT[":"] = [0, 0x36, 0x36, 0, 0]
_FONT[","] = [0, 0x50, 0x30, 0, 0]


class Canvas:
	def __init__(self, width, height, color=(255, 255, 255)):
		self.width, self.height = width, height
		self.rows = [[color] * width for _ in range(height)]

	def fill(self, x, y, width, height, color):
		for row in range(max(0, y), min(self.height, y + height)):
			self.rows[row][max(0, x):min(self.width, x + width)] = [color] * (min(self.width, x + width) - max(0, x))

	def draw(self, x, y, pixels, zoom=1):
		for dy, line in enumerate(pixels):
			for z in range(zoom):
				row = y + dy * zoom + z
				if 0 <= row < self.height:
					expanded = [p for p in line for _ in range(zoom)] if zoom > 1 else line
					self.rows[row][x:x + len(expanded)] = expanded[:max(0, self.width - x)]

	def text(self, x, y, text, color=(40, 40, 40)):
		for character in text.upper():
			for dx, column in enumerate(_FONT.get(character, [0] * 5)):
				for dy in range(7):
					if column >> dy & 1 and 0 <= x + dx < self.width and 0 <= y + dy < self.height:
						self.rows[y + dy][x + dx] = color
			x += 6

	def save(self, path):
		write(path, self.rows)
