#!/bin/bash
# dtb-check.sh <directory of Mac device tree blobs> [<a Mac's live tree> ...]
#
# Runs the host tests of the Apple Silicon drivers that read the device
# tree against every Mac's tree: what the EFI loader lets start, the
# headphone jack's way through the tree, the CPU clusters, the USB-C port
# controllers. No Haiku and no Mac needed.
#
# The directory holds the trees of the Asahi Linux device tree sources
# (build-asahi-dtbs.sh makes them), named <soc>-<board>.dtb. The M1 Macs
# (t8103-*) must be accepted everywhere; every other chip must be declined
# cleanly by the loader, and by the drivers that check for themselves.
# Further arguments are trees taken from a running Mac (/sys/firmware/fdt
# under Linux), with what m1n1 adds: treated as M1 trees.
#
# Needs: c++, cc, dtc.
set -e
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../.." && pwd)
dir=${1:?usage: dtb-check.sh <dtb directory> [<live tree> ...]}
shift
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

m1=( "$dir"/t8103-*.dtb "$@" )
other=()
for tree in "$dir"/*.dtb; do
	case $(basename "$tree") in
		t8103-*) ;;
		*) other+=("$tree") ;;
	esac
done
[ -e "${m1[0]}" ] || { echo "no t8103-*.dtb in $dir"; exit 2; }

failures=0
step() {
	echo
	echo "=== $1"
	shift
	if ! "$@" > "$work/log" 2>&1; then
		cat "$work/log"
		echo "FAILED: $*"
		failures=$((failures + 1))
	else
		grep -v '^refused:\|/tmp/' "$work/log" | tail -n 60
	fi
}

# the loader
libfdt=$top/src/libs/libfdt
for source in fdt.c fdt_ro.c; do
	cc -O1 -I"$top/headers/libs/libfdt" -c -o "$work/${source%.c}.o" \
		"$libfdt/$source"
done
c++ -std=c++17 -O1 -Wall -I"$top/headers/libs/libfdt" \
	-I"$top/src/system/boot/platform/efi" -o "$work/platform_check" \
	"$here/dtb-check/platform_check.cpp" "$work"/fdt.o "$work"/fdt_ro.o
step "EFI loader: M1 Macs start" "$work/platform_check" yes "${m1[@]}"
[ ${#other[@]} -eq 0 ] \
	|| step "EFI loader: other chips are declined" "$work/platform_check" no "${other[@]}"

# Every M1 tree has a headphone codec the driver finds its way to; on the
# other chips (CS42L84) it finds none.
step "headphone jack (apple_audio)" \
	bash "$top/src/add-ons/kernel/drivers/audio/apple/test/run.sh" \
	"${m1[@]}" --decline "${other[@]}"

# The M1's cluster controllers; the M1 Pro and Max list them as compatible
# with the M1's, the rest have another kind (or, the Ultra, more clusters).
cpufreq_ok=( "${m1[@]}" )
cpufreq_no=()
for tree in "${other[@]}"; do
	case $(basename "$tree") in
		t6000-*|t6001-*) cpufreq_ok+=("$tree") ;;
		*) cpufreq_no+=("$tree") ;;
	esac
done
step "CPU frequency (apple_cluster)" \
	bash "$top/src/add-ons/kernel/power/cpufreq/apple_cluster/test/run.sh" \
	"${cpufreq_ok[@]}" --decline "${cpufreq_no[@]}"

# Port controllers: each with a connector leads to a DWC3 core (the M1
# Macs; later ones have other controllers too, which the driver ignores).
step "USB-C port controllers (apple_cd321x)" \
	bash "$top/src/add-ons/kernel/drivers/power/apple_cd321x/test/run.sh" \
	"${m1[@]}"

# the SSD's write policy (no tree: the lab Mac's partition table)
step "internal SSD (apple_nvme)" \
	bash "$top/src/add-ons/kernel/drivers/disk/apple_nvme/test/run.sh"

echo
if [ $failures -ne 0 ]; then
	echo "$failures FAILED"
	exit 1
fi
echo "all passed (${#m1[@]} M1 trees, ${#other[@]} others)"
