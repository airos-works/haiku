#!/bin/bash
# Host test of the hardware independent part of the Apple cluster cpufreq
# module (cluster_opp.cpp): what it reads of the device tree (clusters, their
# CPUs, their operating points), what it refuses, and the arithmetic of the
# scheduler's requests. No Haiku and no Mac needed.
#
# usage: run.sh [<a Mac's real device tree blob> ...] [--decline <blob> ...]
#   a real tree only has to be accepted; its clusters are printed; the trees
#   after --decline have to be refused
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
	-fno-sanitize-recover=undefined $includes -o "$work/opp_test" \
	"$here/opp_test.cpp" "$here/../cluster_opp.cpp" "$work"/fdt.o \
	"$work"/fdt_ro.o

"$work/opp_test" steps

dts=$here/apple-cpus.dts
dtc -q -I dts -O dtb -o "$work/cpus.dtb" "$dts"
"$work/opp_test" tree "$work/cpus.dtb" 0:2:3:600:1332:1332 \
	1:2:6:600:3204:2988

# refuse <text of the problem> <sed expression that breaks the tree>
refuse() {
	sed "$2" "$dts" > "$work/broken.dts"
	if cmp -s "$dts" "$work/broken.dts"; then
		echo "FAILED: \"$2\" changes nothing"
		exit 1
	fi
	dtc -q -I dts -O dtb -o "$work/broken.dtb" "$work/broken.dts"
	"$work/opp_test" refuse "$work/broken.dtb" "$1"
}
refuse "not compatible with apple,t8103-cluster-cpufreq" \
	's/"apple,t8103-cluster-cpufreq", //'
refuse "not compatible with apple,t8103-cluster-cpufreq" \
	's/apple,t8103-cluster-cpufreq/apple,t8112-cluster-cpufreq/'
refuse "performance-domains" '0,/performance-domains = <&cpufreq_e>;/s///'
refuse "without operating-points-v2" \
	'0,/operating-points-v2 = <&pcluster_opp>;/s///'
refuse "without opp-level" '0,/opp-level = <2>;/s///'
refuse "without opp-hz" '0,/opp-hz = \/bits\/ 64 <972000000>;/s///'
refuse "not from 1 to 15" 's/opp-level = <15>;/opp-level = <16>;/'
refuse "not from 1 to 15" 's/opp-level = <12>;/opp-level = <0>;/'
refuse "do not rise" 's/opp-level = <7>;/opp-level = <3>;/'
refuse "do not rise" 's/opp-level = <3>;/opp-level = <2>;/'
refuse "do not rise" 's/<1332000000>/<972000000>/'
refuse "out of any range" 's/<1332000000>/<1332>/'
refuse "turbo-mode operating point below" \
	'0,/clock-latency-ns = <8000>;/s//clock-latency-ns = <8000>; turbo-mode;/'
refuse "different operating points" \
	'0,/operating-points-v2 = <&pcluster_opp>;/s//operating-points-v2 = <\&ecluster_opp>;/'
refuse "no operating-points-v2 table" \
	'/pcluster_opp: opp-table-1 {/,/opp04/s/compatible = "operating-points-v2";/compatible = "something-else";/'
refuse "without registers" \
	'0,/reg = <0x2 0x10e20000 0x0 0x1000>;/s///'
refuse "no /cpus" 's/^\tcpus {/\tprocessors {/'

# after --decline: trees the module has to refuse, for whatever reason it
# gives (M2: "apple,t8112-cluster-cpufreq" without the M1's; the M1 Ultra:
# more clusters than it keeps)
decline=
for tree in "$@"; do
	if [ "$tree" = --decline ]; then
		decline=1
		continue
	fi
	if [ -n "$decline" ]; then
		"$work/opp_test" refuse "$tree" ""
	else
		"$work/opp_test" tree "$tree"
	fi
done
echo "all passed"
