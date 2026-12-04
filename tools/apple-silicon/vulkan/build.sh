#!/usr/bin/env bash
# The lab's Vulkan tests for the M1's GPU (honeykrisp on apple_agx), cross-built
# for air/OS arm64 (docs/apple-silicon/LAB.md, "Vulkan"):
#
#   vkagx     a deterministic off-screen render (textured, depth-tested,
#             blended triangles; no trigonometry) and a compute check; its
#             last frame's hash is the same as on Fedora's honeykrisp on the
#             same Mac
#   vksparse  sparse residency buffers: random binds, unbinds and rebinds
#             (apple_agx's VM_BIND), every block checked
#   vkswap    docs/x399-workstation/tests/vkswap.cpp: a swapchain in a
#             Wayland window, every presented frame checked in the server's
#             buffers, frames/s and processor time per frame
#   wltest    the in-process Wayland server without a GPU (airos-works/haiku
#             #289, #291): "exit" ends a program with its window's requests
#             queued, "area" draws from a pool over an area
#             (haiku_shm_area_v1), "direct" asks haiku_wl_direct_api() where
#             frames go (also on x86_64: build it with that CROSS/SYSROOT);
#             wlexitloop.sh runs "exit" many times and counts debugger calls
#   segvtrace.so   LD_PRELOAD: a crash's pc, lr and frame chain as image +
#             offset (arm64 has no Debugger); addr2line on the build host
#
#   build.sh SYSROOT OUT
#
# wayland-scanner (the host's, of libwayland's version) in PATH.
# SYSROOT: an arm64 sysroot with the Vulkan headers, libvulkan and
# libwayland-client (airos-ci's deps/build-gl.sh GL sysroot after its Vulkan
# step: $AIROS_WORK/gl/sysroot). The SPIR-V headers are checked in; after a
# change to a shader: glslangValidator -V --vn spv_<name>_<stage> \
#     -o spv_<name>_<stage>.h <name>.<stage>
# vkagx and vksparse also build on Linux (gcc -O2 vkagx.c -lvulkan).
set -euo pipefail
SYSROOT=${1:?usage: build.sh SYSROOT OUT}
OUT=${2:?usage: build.sh SYSROOT OUT}
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
TREE=$(cd "$HERE/../../.." && pwd)
CROSS=${CROSS:-$(. /data1/airos/sdk/arm64/env.sh && echo "$CROSS")}
SPECS=${UNWIND_SPECS:-/data1/airos/sdk/arm64/shared-unwinder.specs}
system=$SYSROOT/boot/system
mkdir -p "$OUT"
cc() { "${CROSS}gcc" --sysroot="$SYSROOT" -specs="$SPECS" "$@"; }
cc -O2 -Wall -Wno-missing-field-initializers -I"$HERE" -o "$OUT/vkagx" \
	"$HERE/vkagx.c" -L"$system/lib" -lvulkan
cc -O2 -Wall -Wno-missing-field-initializers -I"$HERE" -o "$OUT/vksparse" \
	"$HERE/vksparse.c" -L"$system/lib" -lvulkan
cc -O1 -fPIC -shared -o "$OUT/segvtrace.so" "$HERE/segvtrace.c"
# vkswap: its xdg-shell protocol code from the sysroot's wayland-protocols
xdg=$system/data/wayland-protocols/stable/xdg-shell/xdg-shell.xml
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
wayland-scanner client-header "$xdg" "$work/xdg-shell-client-protocol.h"
wayland-scanner private-code "$xdg" "$work/xdg-shell-protocol.c"
cc -O2 -c -o "$work/xdg-shell-protocol.o" "$work/xdg-shell-protocol.c"
"${CROSS}g++" --sysroot="$SYSROOT" -specs="$SPECS" -O2 -I"$work" -o "$OUT/vkswap" \
	"$TREE/docs/x399-workstation/tests/vkswap.cpp" "$work/xdg-shell-protocol.o" \
	-L"$system/lib" -lwayland-client -lbe
# wltest: xdg-shell and the server's haiku_shm_area_v1
area=$HERE/haiku-shm-area-v1.xml
wayland-scanner client-header "$area" "$work/haiku-shm-area-v1-client-protocol.h"
wayland-scanner private-code "$area" "$work/haiku-shm-area-v1-protocol.c"
cc -O2 -c -o "$work/haiku-shm-area-v1-protocol.o" "$work/haiku-shm-area-v1-protocol.c"
"${CROSS}g++" --sysroot="$SYSROOT" -specs="$SPECS" -O2 -I"$work" -I"$HERE" -o "$OUT/wltest" \
	"$HERE/wltest.cpp" "$work/xdg-shell-protocol.o" "$work/haiku-shm-area-v1-protocol.o" \
	"$system/lib/libwayland-client.so" -lbe
ls -la "$OUT"
