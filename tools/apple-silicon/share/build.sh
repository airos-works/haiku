#!/usr/bin/env bash
# The lab's tests of buffers and sync objects shared through file
# descriptors on the M1 (apple_agx ABI 3, airos-works/haiku#290), cross-built
# for air/OS arm64 (docs/apple-silicon/LAB.md, "Sharing buffers and sync
# objects"):
#
#   agxshare   apple_agx's object descriptors through its ioctls alone (no
#              Mesa, no GPU work): buffers between opens and teams, the
#              refusals that keep them to the teams given them, sync objects,
#              sync files, a team's death, churn; the driver's counts after
#   vkshare    Vulkan images, semaphores and fences between two processes
#              (OPAQUE_FD optimal and linear, DMA_BUF with a DRM format
#              modifier; sync files of GPU work poll()ed)
#   glvkshare  GL ES and Vulkan on one image in one process
#              (GL_EXT_memory_object_fd, GL_EXT_semaphore_fd)
#
#   build.sh SYSROOT OUT
#
# SYSROOT: an arm64 sysroot with the Vulkan headers, libvulkan, libEGL and
# libGLESv2 (airos-ci's deps/build-gl.sh GL sysroot: $AIROS_WORK/gl/sysroot).
# agxshare and the others need the air/OS tree's apple_agx_haiku.h (by
# path). vkshare and glvkshare also build on Linux without it.
set -euo pipefail
SYSROOT=${1:?usage: build.sh SYSROOT OUT}
OUT=${2:?usage: build.sh SYSROOT OUT}
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
TREE=$(cd "$HERE/../../.." && pwd)
CROSS=${CROSS:-$(. /data1/airos/sdk/arm64/env.sh && echo "$CROSS")}
SPECS=${UNWIND_SPECS:-/data1/airos/sdk/arm64/shared-unwinder.specs}
system=$SYSROOT/boot/system
mkdir -p "$OUT"
cc() {
	"${CROSS}gcc" --sysroot="$SYSROOT" -specs="$SPECS" -O2 -g -Wall -Wextra \
		-Wno-missing-field-initializers -Wno-unused-parameter \
		-I"$TREE/headers/private" -I"$HERE" "$@"
}
cc -o "$OUT/agxshare" "$HERE/agxshare.c" -lnetwork
cc -o "$OUT/vkshare" "$HERE/vkshare.c" -L"$system/lib" -lvulkan -lnetwork
cc -o "$OUT/glvkshare" "$HERE/glvkshare.c" -L"$system/lib" -lvulkan \
	-lEGL -lGLESv2
ls -la "$OUT"
