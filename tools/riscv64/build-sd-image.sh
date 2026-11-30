#!/usr/bin/env bash
# Make the air/OS SD card image for RISC-V boards from the image jam builds
# (jam -q @airos-riscv64: haiku-airos-riscv64.mmc):
#
#   8 KiB     the boot chain of the ClockworkPi uConsole and DevTerm R-01
#             (Allwinner D1): U-Boot's SPL, OpenSBI and U-Boot
#             (d1/build-u-boot.sh), where the D1's boot ROM looks for it
#   p1 4 MiB  EFI system partition: EFI/BOOT/BOOTRISCV64.EFI (Haiku's
#             loader), which the U-Boot above and the UEFI firmware of other
#             boards start, and uEnv.txt for the vendor U-Boot of the
#             StarFive JH7110 boards
#   p2        Haiku's BFS volume
#   p3        vf2_uEnv.txt for the StarFive SDK U-Boot (VisionFive 2)
#
#   build-sd-image.sh <mmc image> <output image> [u-boot-sunxi-with-spl.bin]
#
# Without the third argument the boot chain is built (d1/build-u-boot.sh,
# which needs a riscv64-linux-gnu cross compiler). The partitions are jam's
# (build/jam/images/MMCImage); only the gap ahead of the first one changes.
# Flash the result to a card (dd, Etcher). No root needed.
set -euo pipefail

MMC_IMAGE=${1:?usage: build-sd-image.sh <mmc image> <output image> [u-boot-sunxi-with-spl.bin]}
OUTPUT=${2:?usage: build-sd-image.sh <mmc image> <output image> [u-boot-sunxi-with-spl.bin]}
BOOT_CHAIN=${3:-}
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# where the D1's boot ROM reads the SPL from an SD card
BOOT_CHAIN_OFFSET=8192

[[ -f $MMC_IMAGE ]] || { echo "missing $MMC_IMAGE" >&2; exit 1; }
if [[ -z $BOOT_CHAIN ]]; then
	BOOT_CHAIN=$("$HERE/d1/build-u-boot.sh")
fi
[[ -s $BOOT_CHAIN ]] || { echo "missing boot chain $BOOT_CHAIN" >&2; exit 1; }

# The first partition's start, from the MBR (entry 1 at 446, LBA at +8).
firstSector=$(od -A n -t u4 -j 454 -N 4 "$MMC_IMAGE" | tr -d ' ')
signature=$(od -A n -t x1 -j 510 -N 2 "$MMC_IMAGE" | tr -d ' ')
[[ $signature == 55aa && $firstSector -gt 0 ]] \
	|| { echo "$MMC_IMAGE has no MBR partition table" >&2; exit 1; }
chainSize=$(stat -c %s "$BOOT_CHAIN")
if (( BOOT_CHAIN_OFFSET + chainSize > firstSector * 512 )); then
	echo "the boot chain ($chainSize bytes at $BOOT_CHAIN_OFFSET) does not fit" \
		"ahead of the first partition (sector $firstSector)" >&2
	exit 1
fi
# An Allwinner SPL starts with a jump and "eGON.BT0".
[[ $(od -A n -c -j 4 -N 8 "$BOOT_CHAIN" | tr -d ' ') == eGON.BT0 ]] \
	|| { echo "$BOOT_CHAIN does not start with an Allwinner SPL" >&2; exit 1; }

cp --sparse=always "$MMC_IMAGE" "$OUTPUT"
dd if="$BOOT_CHAIN" of="$OUTPUT" bs=512 seek=$((BOOT_CHAIN_OFFSET / 512)) \
	conv=notrunc status=none
echo "$OUTPUT: boot chain of $chainSize bytes at $BOOT_CHAIN_OFFSET," \
	"first partition at sector $firstSector"
