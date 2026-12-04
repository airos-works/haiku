#!/bin/bash
# Host test of the hardware independent part of the port controller driver
# (cd321x_port.cpp): the role a pair of status registers means, and the way
# through the device tree from a port controller to the USB controller of its
# port. No Haiku and no Mac needed.
#
# usage: run.sh [<a Mac's real device tree blob> ...]
#   every "apple,cd321x" node of a real tree has to lead to a DWC3 core and
#   have a label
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
	-fno-sanitize-recover=undefined $includes -o "$work/port_test" \
	"$here/port_test.cpp" "$here/../cd321x_port.cpp" "$work"/fdt.o \
	"$work"/fdt_ro.o

"$work/port_test" roles
"$work/port_test" dp

dtc -q -I dts -O dtb -o "$work/ports.dtb" "$here/apple-ports.dts"
"$work/port_test" tree "$work/ports.dtb" \
	"usb-pd@38=usb@382280000,USB-C Back-right" \
	"usb-pd@3f=usb@502280000,USB-C Back-left" \
	"usb-pd@40=none," "usb-pd@41=none,"

for tree in "$@"; do
	"$work/port_test" tree "$tree"
done
echo "all passed"
