#!/bin/bash
# Host test of what apple_nvme makes of a trim (B_TRIM_DEVICE) before it
# sends anything: the byte ranges as blocks (nvme_disk's trim_range.h), the
# check against the writable range (trim_check.h), and the ranges of the
# Dataset Management commands; and of which partitions it lets air/OS write
# when its settings say nothing (gpt_policy.h), on the lab Mac's partition
# table (test/lab-gpt.bin, an sgdisk backup). No Haiku and no Mac needed.
#
# usage: run.sh
# Needs: c++.
set -e
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../../../../../../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

c++ -std=c++17 -g -O1 -Wall -Wextra -fsanitize=address,undefined \
	-fno-sanitize-recover=undefined -I"$here/.." \
	-I"$top/src/add-ons/kernel/drivers/disk/nvme" -o "$work/trim_test" \
	"$here/trim_test.cpp"
"$work/trim_test"

c++ -std=c++17 -g -O1 -Wall -Wextra -fsanitize=address,undefined \
	-fno-sanitize-recover=undefined -I"$here/.." -o "$work/gpt_test" \
	"$here/gpt_test.cpp"
"$work/gpt_test" "$here/lab-gpt.bin"
