#!/bin/sh
# nvme-stress-269.sh sync|raw SECONDS [PARTITION]
# Stress for airos-works/haiku#269: writes of part of a 4 KiB block while
# other threads read the disk.
#   sync: create and remove a file and sync, again and again: every sync
#         flushes BFS's log, which writes the superblock (512 bytes at 512)
#   raw:  rewrite the 512 bytes at 2048 of PARTITION (unused bytes of BFS's
#         block 0) with what they hold
# Three readers read the raw disk in 16 MiB pieces meanwhile (reads only).
mode=$1
seconds=$2
part=${3:-}
D=/dev/disk/nvme/0/raw
start=$(date +%s)
end=$((start + seconds))
rm -f /tmp/r269.*
for i in 1 2 3; do
	(off=$((i * 7000)); n=0
	while [ "$(date +%s)" -lt $end ]; do
		dd if=$D of=/dev/null bs=1048576 count=16 skip=$off 2>/dev/null
		off=$(( (off + 16) % 400000 )); n=$((n + 1))
	done
	echo "reader $i: $n reads of 16 MiB") &
done
n=0
if [ "$mode" = raw ]; then
	dd if="$part" of=/tmp/b269 bs=512 skip=4 count=1 2>/dev/null || exit 1
	echo "bytes 2048-2559 of $part: $(od -An -tx1 /tmp/b269 | tr -d ' \n' | head -c 32)..."
fi
while [ "$(date +%s)" -lt $end ]; do
	if [ "$mode" = raw ]; then
		dd if=/tmp/b269 of="$part" bs=512 seek=4 count=1 conv=notrunc 2>/dev/null
	else
		echo x > /boot/home/t269.$n
		rm /boot/home/t269.$n
		sync
	fi
	n=$((n + 1))
	[ $((n % 100)) = 0 ] && echo "$(( $(date +%s) - start )) s: $n $mode writes"
done
wait
echo "DONE: $n $mode writes in $(( $(date +%s) - start )) s"
