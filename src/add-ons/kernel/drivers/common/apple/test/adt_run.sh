#!/bin/bash
# Host test of the ADT reader (apple_adt.cpp). With a dump of a Mac's ADT
# (the "adt" phram region of /reserved-memory, read from /dev/misc/mem;
# never committed), also prints what the external display coprocessor needs.
#
# usage: adt_run.sh [<ADT dump>]
set -e
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
c++ -std=c++17 -g -O1 -Wall -Wextra -fsanitize=address,undefined \
	-fno-sanitize-recover=undefined -I"$here/host" -I"$here/.." \
	-o "$work/adt_test" "$here/adt_test.cpp" "$here/../apple_adt.cpp"
"$work/adt_test" "$@"
echo "all passed"
