#!/usr/bin/env bash
# Boot a riscv64 air/OS image in QEMU's "virt" machine: OpenSBI (QEMU's own),
# U-Boot in S-mode as the UEFI firmware, the image as a virtio disk.
#
#   qemu-run.sh <image> [extra qemu arguments]
#
# UBOOT   U-Boot for qemu-riscv64_smode (u-boot.bin). Default: Ubuntu's
#         u-boot-qemu package, installed or unpacked under
#         /mnt/HaikuWork/build/riscv64-fw/root (apt download u-boot-qemu;
#         dpkg-deb -x).
# MEMORY  guest memory in MiB (default 1024, what the uConsole R-01 has)
# CPUS    guest CPUs (default 1, as the R-01)
# SERIAL  file the serial console is logged to (default: the terminal)
# QMP     UNIX socket for QMP (screendump, input), none by default
# DISPLAY_OPT  -display argument (default "none")
#
# The image is opened with snapshot=on: the run leaves it unchanged.
set -euo pipefail

IMAGE=${1:?usage: qemu-run.sh <image> [qemu arguments]}
shift
UBOOT=${UBOOT:-}
if [[ -z $UBOOT ]]; then
	for candidate in /usr/lib/u-boot/qemu-riscv64_smode/u-boot.bin \
			/mnt/HaikuWork/build/riscv64-fw/root/usr/lib/u-boot/qemu-riscv64_smode/u-boot.bin; do
		[[ -f $candidate ]] && UBOOT=$candidate && break
	done
fi
[[ -f $UBOOT ]] || { echo "no U-Boot for qemu-riscv64_smode (set UBOOT)" >&2; exit 1; }

serial=(-serial mon:stdio)
[[ -z ${SERIAL:-} ]] || serial=(-serial "file:$SERIAL")
qmp=()
[[ -z ${QMP:-} ]] || qmp=(-qmp "unix:$QMP,server,nowait")

exec qemu-system-riscv64 -M virt -cpu rv64 -m "${MEMORY:-1024}" -smp "${CPUS:-1}" \
	-bios default -kernel "$UBOOT" \
	-drive "file=$IMAGE,if=none,format=raw,id=disk,snapshot=on" \
	-device virtio-blk-device,drive=disk \
	-device virtio-gpu-device \
	-device qemu-xhci -device usb-kbd -device usb-tablet \
	-netdev user,id=net -device virtio-net-device,netdev=net \
	-display "${DISPLAY_OPT:-none}" "${serial[@]}" "${qmp[@]}" "$@"
