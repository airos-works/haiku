#!/bin/bash
# Host test of the GPU driver's parts that need neither the kernel nor the
# Mac:
#  - the firmware structures (agx_fw_13_5.h) against m1n1's Python model of
#    firmware 13.5 on a G13 (layout.py; the model itself if <m1n1> is
#    given, else the saved table m1n1-13.5-g13.txt);
#  - the soft float;
#  - HwDataA, HwDataB and Globals built from a Mac's real device tree; with
#    <blobs>, a directory with m1n1's own blobs as the probe saved them
#    (m1n1-hwdata_a.bin, m1n1-hwdata_b.bin, m1n1-globals.bin), compared
#    byte by byte, every difference named by its field (blobdiff.py);
#  - the UAT page tables: mappings, refusals, the tables walked by m1n1's
#    decoding of their entries (uat_walk.py, needs <m1n1>);
#  - fences, sync objects, reservations and shared buffers' references
#    (sync_test.cpp, agx_sync.cpp; also alone: run.sh sync).
#
# usage: run.sh <device tree blob> [<m1n1 proxyclient dir> [<blobs>]]
#   (the lab's: state/ref/fedora-7.2.12.dtb, m1n1/proxyclient; m1n1's model
#   needs Python with "construct": PYTHON=/mnt/HaikuWork/m1imac/venv/bin/python)
#
# Needs: c++, cc, python3.
set -e
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../../../../../../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
trap 'echo "FAILED at line $LINENO of run.sh"' ERR
python=${PYTHON:-python3}

sync_test() {
	c++ -std=c++17 -g -O1 -Wall -Wextra -fsanitize=address,undefined \
		-fno-sanitize-recover=undefined -I"$here/host" -I"$here/.." \
		-o "$work/sync_test" "$here/sync_test.cpp" "$here/../agx_sync.cpp"
	"$work/sync_test"
}
if [ "$1" = sync ]; then
	sync_test
	exit 0
fi

[ -n "$1" ] || { sed -n '2,21p' "$0"; exit 2; }
dtb=$1
m1n1=$2
blobs=$3

libfdt=$top/src/libs/libfdt
includes="-I$top/headers/libs/libfdt -I$here/host -I$here/.."
for source in fdt.c fdt_ro.c; do
	cc -g -O1 -Wall -fsanitize=address,undefined $includes -c \
		-o "$work/${source%.c}.o" "$libfdt/$source"
done
c++ -std=c++17 -g -O1 -Wall -Wextra -fsanitize=address,undefined \
	-fno-sanitize-recover=undefined $includes -o "$work/agx_test" \
	"$here/agx_test.cpp" "$here/../agx_initdata.cpp" "$here/../agx_uat.cpp" \
	"$work"/fdt.o "$work"/fdt_ro.o

if [ -n "$m1n1" ]; then
	$python "$here/layout.py" check "$m1n1"
else
	$python "$here/layout.py" check "$here/m1n1-13.5-g13.txt"
fi

"$work/agx_test" float
"$work/agx_test" blobs "$dtb" "$work"
if [ -n "$blobs" ]; then
	$python "$here/blobdiff.py" "$here/m1n1-13.5-g13.txt" "$work" "$blobs"
fi

"$work/agx_test" uat "$work"
if [ -n "$m1n1" ]; then
	for half in kernel lower; do
		$python -I "$here/uat_walk.py" "$m1n1" "$work/uat-$half.bin" \
			"$work/uat-$half.expected"
	done
fi
sync_test
echo "all passed"
