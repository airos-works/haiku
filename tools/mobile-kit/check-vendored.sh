#!/bin/bash
# Mobile Kit: checks the copies of headers/os/MobileKit.h that applications
# vendor (vendor/mobile-kit/, third_party/mobile-kit/), and that the kit's
# own strings are marked for libbe's catalog.
#
#   check-vendored.sh [--strings] [directory...]
#
# For each copy found under the directories (default: the applications
# beside this tree, ../../apps from the repository root) it prints the
# copy's B_MOBILE_KIT_VERSION against the tree's and whether it is the
# same file. It exits 1 when a copy is older than the tree's kit.
# --strings only checks that every KitString("...") in the kit is in
# src/kits/interface/MobileKitStrings.cpp.

set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
kit="$root/headers/os/MobileKit.h"
strings="$root/src/kits/interface/MobileKitStrings.cpp"

version_of() {
	sed -n 's/^#define B_MOBILE_KIT_VERSION \([0-9]*\).*/\1/p' "$1" | head -1
}

check_strings() {
	local missing=0
	# KitString("a") and KitString(x ? "a" : "b")
	while IFS= read -r text; do
		if ! grep -qF "B_TRANSLATE_MARK(\"$text\")" "$strings"; then
			echo "not in the catalog marks: \"$text\""
			missing=1
		fi
	done < <(grep -o 'KitString([^;]*' "$kit" | grep -o '"[^"]*"' \
		| sed 's/^"//; s/"$//' | grep -v '^$' | sort -u)
	return $missing
}

if [ "${1:-}" = "--strings" ]; then
	check_strings && echo "kit strings: all marked"
	exit $?
fi

tree=$(version_of "$kit")
echo "tree: version $tree ($kit)"
[ $# -eq 0 ] && set -- "$root/../../apps"

status=0
while IFS= read -r copy; do
	version=$(version_of "$copy")
	if cmp -s "$copy" "$kit"; then
		state="same"
	elif [ "${version:-0}" -lt "$tree" ]; then
		state="OLDER: copy headers/os/MobileKit.h over it"
		status=1
	elif [ "${version:-0}" -gt "$tree" ]; then
		state="newer than the tree?"
	else
		state="same version, changed: diff it against the tree"
	fi
	echo "version ${version:-?}  $copy  $state"
done < <(find "$@" -name MobileKit.h -path '*mobile-kit*' 2>/dev/null | sort)

check_strings || status=1
exit $status
