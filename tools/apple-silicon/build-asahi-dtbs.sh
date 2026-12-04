#!/bin/bash
# build-asahi-dtbs.sh <Asahi Linux tree> <output directory>
#
# Compiles the device trees of the Apple Silicon Macs (M1 and later) from an
# Asahi Linux kernel tree (arch/arm64/boot/dts/apple; their sources are
# "GPL-2.0+ OR MIT", read as data here) for dtb-check.sh. A sparse checkout
# of arch/arm64/boot/dts/apple and include/dt-bindings is enough:
#	git clone --filter=blob:none --sparse --depth 1 \
#		https://github.com/AsahiLinux/linux.git asahi
#	git -C asahi sparse-checkout set arch/arm64/boot/dts/apple include/dt-bindings
# Asahi's dtc takes floating point cells (<2.4>); they are turned into their
# IEEE 754 bits first, as that dtc stores them.
#
# Needs: cpp, dtc, python3.
set -e
tree=${1:?usage: build-asahi-dtbs.sh <Asahi Linux tree> <output directory>}
out=${2:?usage: build-asahi-dtbs.sh <Asahi Linux tree> <output directory>}
mkdir -p "$out"
dts=$tree/arch/arm64/boot/dts/apple
count=0
for source in "$dts"/t8103-*.dts "$dts"/t8112-*.dts "$dts"/t60[0-4]*.dts \
		"$dts"/t81[2-4]*.dts; do
	[ -e "$source" ] || continue
	name=$(basename "$source" .dts)
	cpp -nostdinc -I "$tree/include" -I "$dts" -undef -x assembler-with-cpp \
			"$source" 2> /dev/null \
		| python3 -c '
import re, struct, sys
def cells(m):
	words = []
	for word in m.group(1).split():
		if re.fullmatch(r"-?\d+\.\d*(e-?\d+)?", word):
			word = "0x%08x" % struct.unpack("<I", struct.pack("<f", float(word)))[0]
		words.append(word)
	return "<" + " ".join(words) + ">"
sys.stdout.write(re.sub(r"<([^<>;]*\d\.\d[^<>;]*)>", cells, sys.stdin.read()))' \
		| dtc -q -I dts -O dtb -o "$out/$name.dtb" -
	count=$((count + 1))
done
echo "$count trees in $out"
