#!/bin/bash
# Host test of apple_firmware_import: the program itself, built for the build
# host, imports from disk images made here with the host's tools; no Haiku
# and no Mac needed.
#
# usage: run.sh [<directory with a Mac's real brcmfmac*/brcmbt* files>]
#   KEEP=<directory> in the environment keeps what a test inside air/OS needs
#   (guest-test.sh): a disk image with blocks of 4096 bytes, the device tree
#   and the list of what has to come out.
#
# The disk images have a GUID partition table (sfdisk) with blocks of 512 and
# of 4096 bytes (a Mac's internal disk has the latter), an EFI system
# partition without the firmware in front of the one that has it, and FAT32,
# FAT16 and FAT12 file systems (mkfs.vfat, mtools) holding "vendorfw" as the
# Asahi Linux installer writes it (make_vendorfw.py). What the importer
# installs is compared with what went into the archive, byte for byte.
#
# Needs: c++, python3, dtc, sfdisk, mkfs.vfat, mtools.
set -e
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
trap 'echo "FAILED at line $LINENO of run.sh"' ERR
real=$1

for tool in c++ python3 dtc sfdisk mkfs.vfat mcopy mmd mdel sha256sum; do
	command -v $tool > /dev/null || PATH=$PATH:/usr/sbin:/sbin
	command -v $tool > /dev/null || { echo "missing: $tool"; exit 2; }
done

flags="-std=c++17 -g -O1 -Wall -Wextra -fsanitize=address,undefined
	-fno-sanitize-recover=undefined -I$here/.."
sources="$here/../ByteReader.cpp $here/../DeviceTree.cpp
	$here/../FatVolume.cpp $here/../FirmwareArchive.cpp
	$here/../GptTable.cpp $here/../Importer.cpp"
c++ $flags -o "$work/import" $sources "$here/../apple_firmware_import.cpp"
c++ $flags -o "$work/unit_test" $sources "$here/unit_test.cpp"

guid=5e1f0c2a-7b3d-4e9a-8c41-2d6b9a0e7f13
dtc -q -I dts -O dtb -o "$work/mac.dtb" "$here/apple-mac.dts"
sed "s/$guid/11111111-2222-3333-4444-555555555555/" "$here/apple-mac.dts" \
	| dtc -q -I dts -O dtb -o "$work/mac-other-partition.dtb" -
sed 's/"apple,arm-platform"/"radxa,rock-5-itx"/; s/apple,j457/rockchip,x/' \
	"$here/apple-mac.dts" | dtc -q -I dts -O dtb -o "$work/not-a-mac.dtb" -

python3 "$here/make_vendorfw.py" "$work/vendorfw" $real

# make_disk <image> <block size> <FAT bits> <megabytes> <what>
#   what: both (tar and cpio), cpio (no tar), none (no vendorfw at all)
make_disk() {
	local image=$1 block=$2 bits=$3 megabytes=$4 what=$5
	local fat=$work/fat.img other=$work/other.img
	rm -f "$fat" "$other" "$image"

	truncate -s ${megabytes}M "$fat"
	mkfs.vfat -S $block -F $bits -n "EFI - TEST" "$fat" > /dev/null
	# files that come and go first, so that the archive's clusters are not
	# in one piece
	for i in 1 2 3 4 5 6 7 8 9 10 11 12; do
		head -c $((i * 3001)) /dev/urandom > "$work/filler$i"
		mcopy -i "$fat" "$work/filler$i" ::filler$i.bin
	done
	for i in 1 3 5 7 9 11; do
		mdel -i "$fat" ::filler$i.bin
	done
	mmd -i "$fat" ::EFI ::m1n1
	mcopy -i "$fat" "$work/filler2" ::m1n1/boot.bin
	if [ $what != none ]; then
		mmd -i "$fat" ::vendorfw
		mcopy -i "$fat" "$work/vendorfw/manifest.txt" ::vendorfw/manifest.txt
		[ $what = cpio ] || mcopy -i "$fat" "$work/vendorfw/firmware.tar" \
			::vendorfw/firmware.tar
		mcopy -i "$fat" "$work/vendorfw/firmware.cpio" \
			::vendorfw/firmware.cpio
	fi

	# another EFI system partition in front, as on the lab's Mac
	truncate -s 40M "$other"
	mkfs.vfat -S $block -n OTHER "$other" > /dev/null
	mmd -i "$other" ::EFI

	local blocksPerMegabyte=$((1048576 / block))
	local otherStart=$blocksPerMegabyte
	local otherSize=$((40 * blocksPerMegabyte))
	local fatStart=$((otherStart + otherSize + 3))
		# not on a megabyte: neither are a Mac's partitions
	local fatSize=$((megabytes * blocksPerMegabyte))
	truncate -s $((megabytes + 48))M "$image"
	sfdisk --quiet --sector-size $block "$image" <<-END
		label: gpt
		start=$otherStart, size=$otherSize, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B
		start=$fatStart, size=$fatSize, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B, uuid=$guid
	END
	dd if="$other" of="$image" bs=$block seek=$otherStart conv=notrunc,sparse \
		status=none
	dd if="$fat" of="$image" bs=$block seek=$fatStart conv=notrunc,sparse \
		status=none
	rm -f "$fat" "$other"
}

# check <output directory>: all expected files, and nothing else
check() {
	local out=$1 count=0
	while read -r kind file sum; do
		echo "$sum  $out/$kind/$file" | sha256sum --check --quiet -
		count=$((count + 1))
	done < "$work/vendorfw/expected.txt"
	local found
	found=$(find "$out/wifi" "$out/bluetooth" "$out/aop" "$out/isp" -type f \
		2>/dev/null | wc -l)
	[ "$found" = "$count" ] || {
		echo "FAILED: $found files installed, $count expected"
		find "$out" -type f
		exit 1
	}
	[ ! -e "$out/wifi/.import" ] && [ ! -e "$out/bluetooth/.import" ] \
		&& [ ! -e "$out/aop/.import" ] && [ ! -e "$out/isp/.import" ]
}

run() {
	local out=$1
	shift
	"$work/import" --wifi "$out/wifi" --bluetooth "$out/bluetooth" \
		--aop "$out/aop" --isp "$out/isp" --stamp "$out/stamp" "$@"
}

status=0
disks=
for layout in "512 32 300" "4096 32 300" "512 16 64" "4096 16 300" \
		"512 12 12" ; do
	set -- $layout
	block=$1 bits=$2 megabytes=$3
	name=gpt$block-fat$bits
	disk=$work/$name.img
	make_disk "$disk" $block $bits $megabytes both
	before=$(sha256sum < "$disk")

	out=$work/out-$name
	run "$out" --fdt "$work/mac.dtb" --disk "$disk" -v > "$out.log"
	grep -q "firmware.tar on partition $guid" "$out.log"
	grep -q "had no firmware before" "$out.log"
	check "$out"

	# again: nothing to do, nothing touched
	touch -d '2001-01-01' "$out"/wifi/* "$out"/bluetooth/* "$out"/aop/* \
		"$out"/isp/*
	run "$out" --fdt "$work/mac.dtb" --disk "$disk" -v > "$out.log2"
	grep -q "nothing to do" "$out.log2"
	[ -z "$(find "$out/wifi" "$out/bluetooth" "$out/aop" "$out/isp" -type f \
		-newermt '2002-01-01')" ]

	# a stamp of version 1 (before the light sensor's calibration): done
	# again, the calibration with it
	rm "$out/aop/aop-als-cal.bin"
	sed -i 's/^apple_firmware_import [0-9]*$/apple_firmware_import 1/' \
		"$out/stamp"
	grep -v aop-als-cal "$out/stamp" > "$out/stamp1" && mv "$out/stamp1" \
		"$out/stamp"
	run "$out" --fdt "$work/mac.dtb" --disk "$disk" -v > "$out.log5"
	grep -q "and the light sensor's calibration" "$out.log5" \
		|| grep -q "aop-als-cal.bin" "$out.log5"
	check "$out"

	# a stamp of version 2 (before the camera's calibration files): done
	# again, the camera's files with it
	rm -r "$out/isp"
	sed -i 's/^apple_firmware_import [0-9]*$/apple_firmware_import 2/' \
		"$out/stamp"
	grep -v '/isp_' "$out/stamp" > "$out/stamp1" && mv "$out/stamp1" \
		"$out/stamp"
	run "$out" --fdt "$work/mac.dtb" --disk "$disk" -v > "$out.log6"
	grep -q "2 camera calibration files" "$out.log6"
	check "$out"

	# a file went missing: imported again, and the driver, which has its
	# firmware image and runs, is not to be restarted for it
	rm "$out/wifi/brcmfmac4378b1-pcie.apple,santorini.clm_blob"
	run "$out" --fdt "$work/mac.dtb" --disk "$disk" -v > "$out.log4"
	grep -q "had firmware before: no restart" "$out.log4"
	check "$out"

	# the device tree names a partition that is not there: any EFI system
	# partition with the archive will do
	rm -rf "$out"
	run "$out" --fdt "$work/mac-other-partition.dtb" --disk "$disk" -v \
		> "$out.log3"
	grep -q "trying every EFI system partition" "$out.log3"
	check "$out"

	[ "$before" = "$(sha256sum < "$disk")" ]
	echo "ok: $name (tar)"
	disks="$disks $disk"
done

# only the cpio archive, on blocks of 4096 bytes
disk=$work/cpio.img
make_disk "$disk" 4096 32 300 cpio
out=$work/out-cpio
run "$out" --fdt "$work/mac.dtb" --disk "$disk" -v > "$out.log"
grep -q "firmware.cpio on partition $guid" "$out.log"
check "$out"
echo "ok: gpt4096-fat32 (cpio only)"
disks="$disks $disk"

# the archive changed (another manifest): imported again
python3 - "$work/vendorfw/manifest.txt" <<'END'
import sys
with open(sys.argv[1], "a") as manifest:
    manifest.write("FILE brcm/new SHA256 00\n")
END
make_disk "$disk" 4096 32 300 cpio
touch -d '2001-01-01' "$out"/wifi/*
run "$out" --fdt "$work/mac.dtb" --disk "$disk"
[ -n "$(find "$out/wifi" -type f -newermt '2002-01-01')" ]
check "$out"
echo "ok: a changed archive is imported again"

# an archive given by name, tar and cpio; and a dry run
for format in tar cpio; do
	out=$work/out-file-$format
	run "$out" --fdt "$work/mac.dtb" \
		--archive "$work/vendorfw/firmware.$format"
	check "$out"
done
out=$work/out-dry
run "$out" --fdt "$work/mac.dtb" --archive "$work/vendorfw/firmware.tar" \
	--dry-run > "$out.log"
[ ! -e "$out" ]
[ "$(wc -l < "$out.log")" = "$(wc -l < "$work/vendorfw/expected.txt")" ]
echo "ok: --archive, --dry-run"

# not a Mac, no device tree, no archive: nothing happens, and no failure
out=$work/out-nothing
run "$out" --fdt "$work/not-a-mac.dtb" --disk "$disk"
run "$out" --fdt "$work/does-not-exist" --disk "$disk"
make_disk "$work/empty.img" 4096 32 300 none
run "$out" --fdt "$work/mac.dtb" --disk "$work/empty.img"
run "$out" --fdt "$work/mac.dtb" --disk "$work/vendorfw/firmware.tar"
run "$out" --fdt "$work/mac.dtb" --disk /dev/null
[ ! -e "$out" ]
echo "ok: other machines and disks without the archive"

# a place that cannot be written: an error, and nothing half done
mkdir "$work/out-ro" && chmod 555 "$work/out-ro"
if [ "$(id -u)" != 0 ]; then
	if run "$work/out-ro/x" --fdt "$work/mac.dtb" --disk "$disk" \
			2> "$work/ro.log"; then
		echo "FAILED: no error for a read-only destination"
		exit 1
	fi
	grep -q "cannot create" "$work/ro.log"
	echo "ok: read-only destination"
fi

# the readers themselves, and damaged inputs
"$work/unit_test" "$work/mac.dtb" "$work/vendorfw/firmware.tar" \
	"$work/vendorfw/firmware.cpio" $disks || status=1

if [ -n "$KEEP" ]; then
	mkdir -p "$KEEP"
	cp --sparse=always "$work/gpt4096-fat32.img" "$KEEP/vendorfw-disk.img"
	cp "$work/mac.dtb" "$KEEP/apple-mac.dtb"
	cp "$work/vendorfw/expected.txt" "$KEEP/expected.txt"
fi

[ $status = 0 ] && echo "all tests passed"
exit $status
