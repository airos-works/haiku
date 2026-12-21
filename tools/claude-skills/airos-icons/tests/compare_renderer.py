#!/usr/bin/env python3
"""Compare the Python renderer with the system's own one.

	compare_renderer.py <hvif2raw> <icon.hvif>...

hvif2raw prints the BGRA rows that BIconUtils::GetVectorIcon() draws for each
size it is given; build it with tests/build-hvif2raw.sh. Reports the mean and
the largest difference per icon, and fails when an icon is off by more than
the tolerance.
"""
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from airiconlib import hvif, render

SIZES = [16, 20, 24, 28, 32, 48, 64]
worst, failed = 0, 0
for name in sys.argv[2:]:
	data = Path(name).read_bytes()
	try:
		icon = hvif.decode(data)
	except hvif.HVIFError as error:
		print("%s: skipped, %s" % (name, error))
		continue
	raw = subprocess.run([sys.argv[1], name] + [str(s) for s in SIZES], capture_output=True).stdout
	at, total, count, peak, peak_size = 0, 0, 0, 0, 0
	for size in SIZES:
		for line in render.render(icon, size):
			for pixel in line:
				real = (raw[at + 2], raw[at + 1], raw[at], raw[at + 3])
				at += 4
				# colour counts as much as it is seen
				d = max(abs(real[3] - pixel[3]), max(abs(a * real[3] - b * pixel[3]) // 255 for a, b in zip(real, pixel[:3])))
				total += d
				count += 1
				if d > peak:
					peak, peak_size = d, size
	mean = total / count
	worst = max(worst, mean)
	if mean > 1.0:
		failed += 1
	print("%-50s mean %.3f  largest %3d (at %d px)" % (Path(name).name, mean, peak, peak_size))
print("worst mean difference %.3f of 255, %d icon(s) over 1.0" % (worst, failed))
sys.exit(1 if failed else 0)
