#!/bin/sh
# Run on a writable volume (for the live write overlay, use /boot/home).
set -eu
work=$(mktemp -d "${1:-.}/overwrite-executable.XXXXXX")
trap 'rm -rf "$work"' EXIT

# Keep the inode, as scp does when a destination already exists. Prime
# the executable mappings before overwriting with a different program.
cp /bin/ls "$work/program"
"$work/program" -d "$work" >/dev/null
inode=$(ls -i "$work/program" | awk '{print $1}')
dd if=/bin/echo of="$work/program" conv=notrunc 2>/dev/null
truncate -s "$(wc -c < /bin/echo)" "$work/program"

test "$inode" = "$(ls -i "$work/program" | awk '{print $1}')"
cmp /bin/echo "$work/program"
test "$("$work/program" replacement)" = replacement
