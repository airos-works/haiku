#!/bin/bash
# Distributed under the terms of the MIT License.
#
# Run on a disposable Haiku desktop with a writable system packages directory.
# Exercise the real package daemon and the volume's application index. Do not
# list the test in guest-tests, which also runs on read-only live images.
set -euo pipefail

system=/boot/system
work=$(mktemp -d)
prefix=stub_test_$$
deep=${prefix}_deep
indexed=${prefix}_indexed
shared=${prefix}_shared
signature=application/x-vnd.StubTest-$$
installed=()

cleanup()
{
	for path in "${installed[@]}"; do
		rm -f "$path"
	done
	rm -rf "$work"
}
trap cleanup EXIT

make_package()
{
	local name=$1
	local dir=$work/$name
	mkdir -p "$dir/data/$name"
	echo present > "$dir/data/$name/marker"
	cat > "$dir/.PackageInfo" <<EOF
name            $name
version         1.0-1
architecture    any
summary         "Test deferred package directories"
description     "Temporary package for a packagefs regression test"
packager        "Haiku test <test@example.com>"
vendor          "Haiku"
copyrights      "none"
licenses        "MIT"
provides {
    $name = 1.0-1
}
EOF
	package create -C "$dir" "$work/$name-1.0-1-any.hpkg" >/dev/null
}

make_tree()
{
	local tree=$work/$1/apps/$1/tree
	mkdir -p "$tree"
	# Reach the threshold before walking the deeper entries.
	for n in {00..79}; do
		echo "pre$n" > "$tree/a$n"
	done
	for n in {1..4}; do
		mkdir -p "$tree/node$n/data/sub"
		for k in {00..69}; do
			echo "$n-$k" > "$tree/node$n/data/f$k"
		done
		echo "child-$n" > "$tree/node$n/data/sub/txt"
		ln -s data/sub/txt "$tree/node$n/link"
		addattr -t string Test:Note "attr-$n" "$tree/node$n/data/sub/txt"
	done
	if [[ $1 == "$indexed" ]]; then
		addattr -t mime BEOS:APP_SIG "$signature" "$tree/node4/data/sub/txt"
	fi
	make_package "$1"
}

activate()
{
	local file=$1-1.0-1-any.hpkg
	local target=$system/packages/$file
	local marker=$system/data/$1/marker
	if [[ $2 == on ]]; then
		[[ ! -e $target && ! -L $target && ! -e $marker ]]
		cp "$work/$file" "$target"
		installed+=("$target")
	else
		rm "$target"
	fi
	# The marker is outside the test directory. Watching it doesn't load
	# the very entries whose absence from memory we want to exercise.
	for n in {1..80}; do
		if [[ $2 == on && -f $marker || $2 == off && ! -f $marker ]]; then
			return 0
		fi
		sleep .5
	done
	echo "Timed out switching $1 $2" >&2
	return 1
}

check_tree()
{
	local tree=$system/apps/$1/tree
	[[ $(cat "$tree/node3/link") == child-3 ]]
	[[ $(cat "$tree/node2/data/f66") == 2-66 ]]
	[[ $(cat "$tree/a23") == pre23 ]]
	catattr Test:Note "$tree/node1/data/sub/txt" | grep -q attr-1
	[[ $(find "$tree" -type f | wc -l) -eq 364 ]]
}

make_tree "$indexed"
make_tree "$deep"
mkdir -p "$work/$shared/apps/$deep/tree/node3/data/sub"
echo joined > "$work/$shared/apps/$deep/tree/node3/data/sub/joined"
make_package "$shared"

# A late indexed attribute must be visible before the first directory lookup.
activate "$indexed" on
query -v "$system" "BEOS:APP_SIG==\"$signature\"" > "$work/results"
grep -Fq "/$indexed/tree/node4/data/sub/txt" "$work/results"
check_tree "$indexed"
activate "$indexed" off

# Race first access through a symlink.
activate "$deep" on
readers=()
for i in {1..8}; do
	( [[ $(cat "$system/apps/$deep/tree/node2/link") == child-2 ]] ) &
	readers+=("$!")
done
for pid in "${readers[@]}"; do
	wait "$pid"
done
check_tree "$deep"
activate "$deep" off

# Merge a second package into an untouched directory and remove it again.
activate "$deep" on
activate "$shared" on
joined=$system/apps/$deep/tree/node3/data/sub/joined
[[ $(cat "$joined") == joined ]]
activate "$shared" off
[[ ! -e $joined ]]
check_tree "$deep"
activate "$deep" off

# Removing an untouched tree must remove its directory entry too.
activate "$deep" on
activate "$deep" off
[[ ! -e $system/apps/$deep ]]
echo "Deferred package directories passed"
