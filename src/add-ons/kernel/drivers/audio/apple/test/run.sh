#!/bin/bash
# Host test of the hardware independent part of the Apple Silicon audio
# driver (audio_tree.cpp): the way from the headphone codec through the
# device tree to its I2S cluster, DMA channels, interrupt, IOMMU stream and
# clock, the arithmetic of that clock, and the codec's arithmetic (volume,
# microphone gain, plug state, PLL). No Haiku and no Mac needed.
#
# usage: run.sh [<a Mac's real device tree blob> ...] [--decline <blob> ...]
#   every "cirrus,cs42l83" node of a real tree has to have a route; the trees
#   after --decline (Macs with another codec: M2 and later) must give none
#
# Needs: c++, cc, dtc.
set -e
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../../../../../../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
trap 'echo "FAILED at line $LINENO of run.sh"' ERR

for tool in c++ cc dtc; do
	command -v $tool > /dev/null || { echo "missing: $tool"; exit 2; }
done

libfdt=$top/src/libs/libfdt
includes="-I$top/headers/libs/libfdt -I$here/.."
for source in fdt.c fdt_ro.c; do
	cc -g -O1 -Wall -fsanitize=address,undefined $includes -c \
		-o "$work/${source%.c}.o" "$libfdt/$source"
done
c++ -std=c++17 -g -O1 -Wall -Wextra -fsanitize=address,undefined \
	-fno-sanitize-recover=undefined $includes -o "$work/audio_test" \
	"$here/audio_test.cpp" "$here/../audio_tree.cpp" "$work"/fdt.o \
	"$work"/fdt_ro.o

"$work/audio_test" nco
"$work/audio_test" codec

dtc -q -I dts -O dtb -o "$work/audio.dtb" "$here/apple-audio.dts"
"$work/audio_test" tree "$work/audio.dtb" \
	"cluster=2,tx=8,rx=9,irq=1,aic=626,stream=2,nco=2,parent=900000000,links=2,inverted=1"
# the codec no link names
"$work/audio_test" broken "$work/audio.dtb" codec@49

# trees with one thing wrong each: the driver has to leave them alone
broken() {
	# broken <sed expression> : the jack's codec must have no route
	sed -e "$1" "$here/apple-audio.dts" > "$work/broken.dts"
	if cmp -s "$work/broken.dts" "$here/apple-audio.dts"; then
		echo "FAILED: \"$1\" changes nothing"; exit 1
	fi
	dtc -q -I dts -O dtb -o "$work/broken.dtb" "$work/broken.dts"
	"$work/audio_test" broken "$work/broken.dtb" codec@48
}
broken 's/sound-dai = <&mca 2>;/sound-dai = <\&mca 6>;/'
broken 's/sound-dai = <&mca 2>;/sound-dai = <\&mca 2>, <\&mca 3>;/'
broken 's/sound-dai = <&jack_codec>;/sound-dai = <\&jack_codec>, <\&amp_left>;/'
broken 's/sound-dai = <&jack_codec>;/sound-dai = <\&spare_codec>;/'
broken 's/"apple,test-macaudio", "apple,macaudio"/"apple,test-sound"/'
broken 's/"apple,t8103-mca", "apple,mca"/"apple,other-i2s"/'
broken 's/"apple,t8103-nco", "apple,nco"/"apple,other-clock"/'
broken 's/"apple,t8103-admac", "apple,admac"/"apple,other-dma"/'
broken 's/clock-frequency = <900000000>;//'
broken 's/"tx2a", "rx2a"/"txXa", "rx2a"/'
broken 's/<&admac 8>, <&admac 9>/<\&admac 9>, <\&admac 9>/'
broken 's/dma-channels = <24>;/dma-channels = <8>;/'
broken 's/interrupts-extended = <0>, <&aic 0 626 4>, <0>, <0>;//'
broken 's/interrupts-extended = <0>, <&aic 0 626 4>, <0>, <0>;/interrupts-extended = <0>, <0>, <0>, <0>;/'
broken 's/interrupts-extended = <0>, <&aic 0 626 4>, <0>, <0>;/interrupts-extended = <0>, <\&aic 1 626 4>, <0>, <0>;/'
broken 's/<&nco 0>, <&nco 1>, <&nco 2>/<\&nco 0>, <\&nco 1>, <\&nco 7>/'
broken 's/<0x2 0x38400000 0x0 0x18000>,/<0x2 0x38400000 0x0 0x8000>,/'
# the speakers' link on the jack's cluster too: never a way to the amplifiers
broken 's/sound-dai = <&mca 0>, <&mca 1>;/sound-dai = <\&mca 0>, <\&mca 2>;/'
broken 's/sound-dai = <&mca 0>, <&mca 1>;/sound-dai = <\&mca 2>;/'

mode=tree
for tree in "$@"; do
	if [ "$tree" = --decline ]; then
		mode=none
		continue
	fi
	"$work/audio_test" $mode "$tree"
done
echo "all passed"
