#!/bin/sh
# Copyright 2027, Haiku, Inc. All rights reserved.
# Distributed under the terms of the MIT License.
#
# On Linux run "sh journal_recovery_test.sh prepare DIR" with e2fsprogs.
# Copy DIR to Haiku and run the script with "replay DIR". Copy the results
# back to Linux and run "check DIR" with Python 3. Use a fresh directory.

set -eu
export LC_ALL=C

prepare()
{
	# Keep the original contents of the reused block distinguishable from
	# both versions of its old journalled contents.
	for value in A B C; do
		dd if=/dev/zero bs=1024 count=1 2>/dev/null | tr '\000' "$value" > "$value"
	done
	cat B B > both

	for fs in ext3 ext4; do
		image="$fs.img"
		truncate -s 36M "$image"
		mkfs."$fs" -q -F -b 1024 "$image"
		debugfs -w -R 'write A /target' "$image"
		debugfs -w -R 'write A /control' "$image"
		target=$(debugfs -R 'bmap /target 0' "$image")
		control=$(debugfs -R 'bmap /control 0' "$image")
		test "$target" -gt 0 && test "$control" -gt 0 || exit 1

		options=
		if [ "$fs" = ext4 ]; then
			options='-c -v 3'
		fi
		for state in committed incomplete; do
			copy="$fs-$state.img"
			cp "$image" "$copy"
			# -c on journal_write omits the commit. Neither that
			# transaction's data nor its revoke may take effect.
			omit=
			if [ "$state" = incomplete ]; then
				omit=-c
			fi
			debugfs -w -f - "$copy" <<COMMANDS
journal_open $options
journal_write -b $target,$control both
journal_write $omit -r $target -b $control C
journal_close
COMMANDS
			dumpe2fs -h "$copy" | grep -q needs_recovery
		done
		rm "$image"
	done
}

replay()
{
	mkdir mount
	for image in ext[34]-*.img; do
		mount -t ext2 "$PWD/$image" "$PWD/mount"
		trap 'unmount "$PWD/mount"' EXIT
		case "$image" in
			*-committed.img)
				cmp A mount/target
				cmp C mount/control
				;;
			*-incomplete.img)
				cmp B mount/target
				cmp B mount/control
				;;
		esac
		cp C mount/writable
		unmount "$PWD/mount"
		trap - EXIT
	done
	rmdir mount
}

# Clean unmount resets the start pointer but leaves the transactions on
# disk. Check the IDs Haiku wrote for /writable, including the next ID in
# the superblock. These small fixtures start at block one and never wrap.
check_sequences()
{
	python3 - "$1" <<'PYTHON'
import struct
import subprocess
import sys

journal = subprocess.check_output(['debugfs', '-R', 'cat <8>', sys.argv[1]])
next_id, start = struct.unpack_from('>II', journal, 24)
assert start == 0
sequence = None
for offset in range(1024, len(journal), 1024):
    magic, kind, tid = struct.unpack_from('>III', journal, offset)
    if magic != 0xc03b3998:
        continue
    if kind == 1:
        if sequence is None:
            sequence = tid
        assert tid == sequence, 'wrong descriptor sequence'
    elif kind == 2:
        assert tid == sequence, 'commit and descriptor differ'
        sequence += 1
        if sequence == next_id:
            break
else:
    sys.exit('missing commit or incorrect journal superblock sequence')
PYTHON
}

case "${1-}" in
	prepare)
		mkdir "$2"
		cd "$2"
		prepare
		;;
	replay)
		cd "$2"
		replay
		;;
	check)
		cd "$2"
		for image in ext[34]-*.img; do
			e2fsck -fn "$image"
			check_sequences "$image"
			debugfs -R 'cat /writable' "$image" | cmp C -
		done
		;;
	*)
		echo "usage: $0 prepare|replay|check DIR" >&2
		exit 1
		;;
esac
