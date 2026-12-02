#!/bin/sh
# The importer inside air/OS, on a machine that is no Mac (a virtual one):
# the disk image, device tree and list that run.sh keeps (KEEP=<directory>)
# stand in for the Mac's. Attach vendorfw-disk.img to the machine as a disk
# with blocks of 4096 bytes, read-only, e.g. with QEMU
#
#   -drive if=none,id=fw,format=raw,readonly=on,file=vendorfw-disk.img
#   -device usb-storage,drive=fw,logical_block_size=4096,physical_block_size=4096
#
# and run, inside air/OS:
#
#   guest-test.sh <apple-mac.dtb> <expected.txt>
#
# It prints "guest test passed" at the end, or what went wrong.
dtb=$1
expected=$2
firmware=$(finddir B_SYSTEM_NONPACKAGED_DATA_DIRECTORY)/firmware
failed=0

fail() {
	echo "FAILED: $*"
	failed=1
}

echo "-- on this machine as it is (no Mac): nothing may happen"
rm -rf "$firmware/broadcomfmac/apple-bwfm" "$firmware/bcm4377" \
	"$firmware/apple_aop" "$firmware/apple_firmware_import.stamp"
apple_firmware_import -v || fail "exit status $?"
[ -e "$firmware/apple_firmware_import.stamp" ] && fail "something was imported"

echo "-- as a Mac: the import"
apple_firmware_import -v --fdt "$dtb" || fail "exit status $?"
count=0
while read -r kind file sum; do
	if [ $kind = wifi ]; then
		path=$firmware/broadcomfmac/apple-bwfm/$file
	elif [ $kind = aop ]; then
		path=$firmware/apple_aop/$file
	else
		path=$firmware/bcm4377/$file
	fi
	[ "$(sha256sum < "$path" | cut -d' ' -f1)" = $sum ] || fail "$path"
	count=$((count + 1))
done < "$expected"
found=$(find "$firmware/broadcomfmac/apple-bwfm" "$firmware/bcm4377" \
	"$firmware/apple_aop" -type f | wc -l)
[ $found = $count ] || fail "$found files, $count expected"
cat "$firmware/apple_firmware_import.stamp"

echo "-- again: nothing to do"
start=$(system_time)
apple_firmware_import -v --fdt "$dtb" | grep "nothing to do" \
	|| fail "imported twice"
echo "took $(( ($(system_time) - start) / 1000 )) ms"

echo "-- what the system log has"
grep apple_firmware_import /var/log/syslog | tail -5

[ $failed = 0 ] && echo "guest test passed"
