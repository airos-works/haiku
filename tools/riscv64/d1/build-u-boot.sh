#!/usr/bin/env bash
# Build the boot chain of the ClockworkPi uConsole (and DevTerm) with the R-01
# core module, an Allwinner D1: U-Boot's SPL, OpenSBI and U-Boot, which offers
# UEFI to Haiku's loader. Mainline U-Boot has no D1 support; this is Samuel
# Holland's tree (smaeul/u-boot, branch d1-wip) at a pinned commit, with:
#
#   - this directory's device tree (sun20i-d1-uconsole-r01.dts, over Linux'
#     sun20i-d1-clockworkpi-v3.14.dts): the board, and the core local
#     interrupt controller, without which OpenSBI has no timer and
#     sbi_set_timer() does nothing;
#   - its devterm_r_01_defconfig (the same module and DRAM) with that tree;
#   - one substitution so that its Python libfdt builds with SWIG 4.3+.
#
#   build-u-boot.sh [output u-boot-sunxi-with-spl.bin]
#
# The result goes to the SD card at 8 KiB (build-sd-image.sh). The SPL
# enables the C906's T-Head extensions, the memory attribute bits of page
# table entries among them, which Haiku's loader and kernel then set.
#
# UBOOT_SRC      source tree, cloned if missing
#                (default /mnt/HaikuWork/riscv64/src/u-boot-d1)
# UBOOT_BUILD    build directory (default /mnt/HaikuWork/riscv64/build-uboot)
# CROSS_COMPILE  riscv64 Linux GCC prefix (default riscv64-linux-gnu-)
# OPENSBI        OpenSBI's generic fw_dynamic.bin, which has the D1's platform
#                code and the T-Head CLINT (default: Ubuntu's opensbi package,
#                /usr/lib/riscv64-linux-gnu/opensbi/generic/fw_dynamic.bin;
#                CI builds with 1.8.1)
# HOSTCFLAGS, HOSTLDFLAGS
#                for U-Boot's host tools, which need OpenSSL's headers
#                (libssl-dev) when they are not installed
# Also needed: swig, the Python headers, bison, flex, bc, dtc.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
SRC=${UBOOT_SRC:-/mnt/HaikuWork/riscv64/src/u-boot-d1}
OUT=${UBOOT_BUILD:-/mnt/HaikuWork/riscv64/build-uboot}
REPOSITORY=https://github.com/smaeul/u-boot.git
COMMIT=2e89b706f5c956a70c989cd31665f1429e9a0b48
BOARD=sun20i-d1-uconsole-r01
export CROSS_COMPILE=${CROSS_COMPILE:-riscv64-linux-gnu-}
OPENSBI=${OPENSBI:-/usr/lib/riscv64-linux-gnu/opensbi/generic/fw_dynamic.bin}

command -v "${CROSS_COMPILE}gcc" > /dev/null \
	|| { echo "missing ${CROSS_COMPILE}gcc" >&2; exit 1; }
command -v swig > /dev/null || { echo "missing swig" >&2; exit 1; }
[[ -f $OPENSBI ]] || { echo "missing OpenSBI ($OPENSBI)" >&2; exit 1; }

if [[ ! -d $SRC/.git ]]; then
	mkdir -p "$SRC"
	git -C "$SRC" init -q
	git -C "$SRC" remote add origin "$REPOSITORY"
fi
if [[ $(git -C "$SRC" rev-parse -q --verify HEAD 2>/dev/null) != "$COMMIT" ]]; then
	git -C "$SRC" fetch -q --depth 1 origin "$COMMIT"
	git -C "$SRC" checkout -q -f FETCH_HEAD
fi
# The tree as the commit has it, then this directory's changes.
git -C "$SRC" checkout -q -f "$COMMIT"
git -C "$SRC" clean -qfd arch/riscv/dts
cp "$HERE/sun20i-d1-clockworkpi-v3.14.dts" "$HERE/$BOARD.dts" "$SRC/arch/riscv/dts/"
sed -i "/sun20i-d1-nezha.dtb/a dtb-\$(CONFIG_TARGET_SUN20I_D1) += $BOARD.dtb" \
	"$SRC/arch/riscv/dts/Makefile"
# SWIG 4.3 renamed the function (later U-Boot versions have the same change)
sed -i 's/SWIG_Python_AppendOutput(/SWIG_AppendOutput(/g' \
	"$SRC/scripts/dtc/pylibfdt/libfdt.i_shipped"

mkdir -p "$OUT"
make -s -C "$SRC" O="$OUT" devterm_r_01_defconfig > "$OUT/config.log" 2>&1
sed -i -e "s/^CONFIG_DEFAULT_DEVICE_TREE=.*/CONFIG_DEFAULT_DEVICE_TREE=\"$BOARD\"/" \
	-e "s/^CONFIG_OF_LIST=.*/CONFIG_OF_LIST=\"$BOARD\"/" \
	-e "s/^CONFIG_SPL_OF_LIST=.*/CONFIG_SPL_OF_LIST=\"$BOARD\"/" "$OUT/.config"
make -s -C "$SRC" O="$OUT" olddefconfig >> "$OUT/config.log" 2>&1
grep -q "^CONFIG_DEFAULT_DEVICE_TREE=\"$BOARD\"" "$OUT/.config" \
	|| { echo "the configuration lost its device tree" >&2; exit 1; }
grep -q '^CONFIG_EFI_LOADER=y' "$OUT/.config" \
	|| { echo "the configuration has no UEFI" >&2; exit 1; }

make -s -C "$SRC" O="$OUT" -j"$(nproc)" OPENSBI="$OPENSBI" \
	${HOSTCFLAGS:+HOSTCFLAGS="$HOSTCFLAGS"} \
	${HOSTLDFLAGS:+HOSTLDFLAGS="$HOSTLDFLAGS"} \
	> "$OUT/build.log" 2>&1 || { tail -20 "$OUT/build.log" >&2; exit 1; }

RESULT=$OUT/u-boot-sunxi-with-spl.bin
[[ -s $RESULT ]] || { echo "the build made no $RESULT" >&2; exit 1; }
# OpenSBI has its timer only with the device tree's CLINT node
dtc -I dtb -O dts "$OUT/u-boot.dtb" 2> /dev/null | grep -q 'thead,c900-clint' \
	|| { echo "U-Boot's device tree has no CLINT node" >&2; exit 1; }
if [[ -n ${1:-} ]]; then
	cp "$RESULT" "$1"
fi
echo "$RESULT"
