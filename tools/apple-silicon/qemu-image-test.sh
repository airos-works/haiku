#!/bin/bash
# qemu-image-test.sh start IMAGE LOADER DIR [SSH_PORT]
# qemu-image-test.sh restart DIR [SSH_PORT]
# qemu-image-test.sh shot DIR [NAME]
# qemu-image-test.sh sh DIR 'COMMAND' [SECONDS]
# qemu-image-test.sh stop DIR
#
# Boots an Apple Silicon image in an arm64 QEMU, to see what can be seen of
# it without a Mac: that it reaches the desktop, that its packages activate,
# and that the Apple drivers stay out of the way on another machine.
#
# The images of tools/apple-silicon/UserBuildConfig are bare BFS images (a
# Mac starts the loader from its own EFI system partition, or from memory).
# "start" wraps one in a disk with a GUID partition table: an EFI system
# partition holding LOADER (haiku_loader.efi) as the removable media loader,
# and the image as a BFS partition. The disk is a USB stick of a "virt"
# machine with EDK2 (AAVMF), four Cortex-A72, 4 GiB, a frame buffer of
# 1024x768, and a virtio network card whose port 22 is forwarded from
# 127.0.0.1:SSH_PORT (default 22437): an image with OpenSSH and a key
# (APPLE_LAB_SSH_AUTHORIZED_KEYS) takes
#	ssh -p 22437 user@127.0.0.1
# The serial port's output goes to DIR/serial.log. A lab image has a shell on
# it (apple_serial_shell): "sh" types a command there and prints what the
# log gained in the next SECONDS (default 5). "shot" writes DIR/NAME.png.
# "restart" starts the machine again with the disk as it is (a second boot).
# DISK=nvme in the environment makes the disk an NVMe drive instead of the
# stick (the bus stays free to be played with); QEMU_EXTRA adds options.
# The firmware can sit for minutes before it starts the loader when the host
# is busy; an emulated boot to the desktop takes a few more.
#
# Needs qemu-system-aarch64 with AAVMF, sfdisk, mkfs.vfat and mtools.
set -euo pipefail

usage="usage: qemu-image-test.sh start IMAGE LOADER DIR [SSH_PORT] | restart DIR [SSH_PORT] | shot DIR [NAME] | sh DIR COMMAND [SECONDS] | stop DIR"
command=${1:?$usage}
shift

qmp() {	# qmp DIR COMMAND [ARGUMENTS as JSON]
	python3 -c '
import json, socket, sys
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
f = s.makefile("rwb")
f.readline()
for name, arguments in (("qmp_capabilities", {}),
		(sys.argv[2], json.loads(sys.argv[3]))):
	f.write((json.dumps({"execute": name, "arguments": arguments})
		+ "\n").encode())
	f.flush()
	while True:
		reply = json.loads(f.readline())
		if "return" in reply or "error" in reply:
			break
	if "error" in reply:
		sys.exit(json.dumps(reply))
' "$1/qmp.sock" "$2" "${3:-{\}}"
}

run_qemu() {	# run_qemu PORT, in the directory with disk.img
	local disk=usb-storage,bus=xhci.0,drive=disk
	[[ ${DISK:-usb} != nvme ]] || disk=nvme,drive=disk,serial=airos
	rm -f serial.log serial.sock qmp.sock
	cp /usr/share/AAVMF/AAVMF_VARS.fd vars.fd
	qemu-system-aarch64 -M virt -cpu cortex-a72 -smp 4 -m "${MEM:-4096}" \
		-drive if=pflash,format=raw,readonly=on,file=/usr/share/AAVMF/AAVMF_CODE.fd \
		-drive if=pflash,format=raw,file=vars.fd \
		-device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 \
		-device usb-tablet,bus=xhci.0 \
		-drive if=none,id=disk,format=raw,file=disk.img \
		-device "$disk" \
		-device ramfb \
		-nic "user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:$1-:22" \
		-display none \
		-chardev socket,id=serial,path=serial.sock,server=on,wait=off,logfile=serial.log \
		-serial chardev:serial \
		-qmp unix:qmp.sock,server=on,wait=off -pidfile qemu.pid -daemonize \
		${QEMU_EXTRA:-}
	echo "started: $PWD/serial.log, ssh -p $1 user@127.0.0.1"
}

case $command in
start)
	image=$(readlink -f "${1:?image}")
	loader=$(readlink -f "${2:?loader}")
	dir=${3:?directory}
	port=${4:-22437}
	mkdir -p "$dir"
	dir=$(readlink -f "$dir")
	cd "$dir"

	# 1 MiB of table, 64 MiB of EFI system partition, the image, the
	# backup table
	sectors=$(( $(stat -c %s "$image") / 512 ))
	rm -f disk.img esp.img
	truncate -s $(( (2048 + 131072 + sectors + 2048) * 512 )) disk.img
	sfdisk --quiet disk.img <<EOF
label: gpt
start=2048, size=131072, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B, name=EFI
start=133120, size=$sectors, type=42465331-3BA3-10F1-802A-4861696B7521, name=airOS
EOF
	truncate -s $(( 131072 * 512 )) esp.img
	mkfs.vfat -F 32 -n AIROSEFI esp.img > /dev/null
	mmd -i esp.img ::/EFI ::/EFI/BOOT
	mcopy -i esp.img "$loader" ::/EFI/BOOT/BOOTAA64.EFI
	dd if=esp.img of=disk.img bs=1M seek=1 conv=notrunc,sparse status=none
	dd if="$image" of=disk.img bs=1M seek=65 conv=notrunc,sparse status=none
	rm -f esp.img
	run_qemu "$port"
	;;
restart)
	dir=$(readlink -f "${1:?directory}")
	cd "$dir"
	qmp "$dir" quit > /dev/null 2>&1 || true
	while [[ -e qemu.pid ]] && kill -0 "$(cat qemu.pid)" 2>/dev/null; do
		sleep 1
	done
	run_qemu "${2:-22437}"
	;;
shot)
	dir=$(readlink -f "${1:?directory}")
	name=${2:-screen}
	qmp "$dir" screendump "{\"filename\": \"$dir/$name.png\", \"format\": \"png\"}"
	echo "$dir/$name.png"
	;;
sh)
	dir=$(readlink -f "${1:?directory}")
	python3 -c '
import os, socket, sys, time
directory, command, seconds = sys.argv[1], sys.argv[2], float(sys.argv[3])
log = os.path.join(directory, "serial.log")
start = os.path.getsize(log)
s = socket.socket(socket.AF_UNIX)
s.connect(os.path.join(directory, "serial.sock"))
s.sendall(command.encode() + b"\n")
time.sleep(seconds)
s.close()
with open(log, "rb") as f:
	f.seek(start)
	sys.stdout.write(f.read().decode("utf-8", "replace"))
' "$dir" "${2:?command}" "${3:-5}"
	;;
stop)
	dir=$(readlink -f "${1:?directory}")
	qmp "$dir" quit > /dev/null 2>&1 || kill "$(cat "$dir/qemu.pid")" 2>/dev/null || true
	;;
*)
	echo "$usage" >&2
	exit 1
	;;
esac
