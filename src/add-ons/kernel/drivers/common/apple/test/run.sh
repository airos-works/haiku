#!/bin/bash
# Host test of the Type-C PHY's sequences (apple_atcphy.cpp): against a
# register file that answers the PHY's waits, with the calibration lists of
# a Mac's real device tree. No Haiku and no Mac needed.
#
# usage: run.sh <a Mac's device tree blob> [<m1n1 tree> <trace> <line>]
#   the tree has to carry the lists m1n1 copies into it
#   (fedora-7.2.12.dtb of the lab: phy@503000000 and phy@383000000);
#   with a trace of Linux bringing up phy@503000000 under m1n1's hypervisor
#   (proxyclient/hv/trace_atc.py) and the line its driver starts at, the
#   writes are compared with Linux': each one that differs is printed, and
#   the test fails unless all of them are expected (expected-diff.txt).
#
# Needs: c++, cc, python3.
set -e
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../../../../../../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
trap 'echo "FAILED at line $LINENO of run.sh"' ERR

[ -n "$1" ] || { sed -n '2,13p' "$0"; exit 2; }
for tool in c++ cc python3; do
	command -v $tool > /dev/null || { echo "missing: $tool"; exit 2; }
done

libfdt=$top/src/libs/libfdt
includes="-I$top/headers/libs/libfdt -I$here/host -I$here/.."
for source in fdt.c fdt_ro.c; do
	cc -g -O1 -Wall -fsanitize=address,undefined $includes -c \
		-o "$work/${source%.c}.o" "$libfdt/$source"
done
c++ -std=c++17 -g -O1 -Wall -Wextra -fsanitize=address,undefined \
	-fno-sanitize-recover=undefined $includes -o "$work/atcphy_test" \
	"$here/atcphy_test.cpp" "$here/../apple_atcphy.cpp" "$work"/fdt.o \
	"$work"/fdt_ro.o

for phy in 0x503000000 0x383000000; do
	"$work/atcphy_test" lists "$1" $phy > "$work/lists"
	grep -q "usable 1" "$work/lists" || { cat "$work/lists"; exit 1; }
	"$work/atcphy_test" rules "$1" $phy
done

if [ -n "$4" ]; then
	python3 "$here/atcphy_trace.py" "$2" "$3" --from "$4" > "$work/linux"
	python3 "$here/atcphy_trace.py" "$2" "$3" --from "$4" --seed > "$work/seed"
	"$work/atcphy_test" sequence "$1" 0x503000000 flipped "$work/seed" \
		| grep '^W' | python3 "$here/atcphy_trace.py" --traced > "$work/ours"
	echo "$(wc -l < "$work/ours") writes, Linux $(wc -l < "$work/linux")"
	diff "$work/linux" "$work/ours" | grep '^[<>]' > "$work/diff" || true
	grep -v "^#" "$here/expected-diff.txt" > "$work/expected"
	if ! diff -u "$work/expected" "$work/diff"; then
		echo "the writes differ from Linux' in other ways than expected"
		exit 1
	fi
fi
echo "all passed"
