#!/usr/bin/env bash
# Mesa's asahi Gallium driver for air/OS on Apple's M1 (OpenGL and OpenGL ES
# on the GPU, through the apple_agx kernel driver's asahi UAPI:
# headers/private/graphics/apple_agx/apple_agx_haiku.h), with softpipe as
# the fallback where the GPU is not there.
#
# Like tools/rpi4/mesa/build.sh, this sits on the ROCK 5's pinned Haiku
# Mesa port (tools/rock5-itx/mesa/build.py): its sysroot, cross file,
# libglvnd and patched Mesa 25.3.6 source (BASE), with this directory's
# patch applied to a copy. Two things more:
#  - the host's asahi_clc (and the mesa_clc and vtn_bindgen2 that go with
#    it), which precompile the asahi driver's OpenCL C library (libagx) at
#    build time, as panfrost_compile does for Panfrost: built once from the
#    pristine 25.3.6 archive with the host's LLVM 18, libclc and
#    SPIRV-LLVM-Translator (-Dtools=asahi, the airos-ci host build's way);
#  - the air/OS tree's apple_agx_haiku.h, which the libdrm stand-in
#    (include/xf86drm.h of the patch) includes.
#
#   build.sh [host|configure|build|collect|image|all]   (default: all)
#
# The result, out/agx-mesa, is a trial directory as the ROCK 5's
# mesa-trial was (LAB.md "The GPU"): copied to /boot/home/agx-mesa,
# "run <program>" starts a program with this Mesa before the system's.
# This Mesa is an EGL vendor of its own (libEGL_asahi.so.0): it offers a
# display only where apple_agx's device answers, and libglvnd otherwise
# goes on to the system's Mesa (softpipe). out/apple-image is the same
# library with its vendor file for the full Apple image (APPLE_AGX_MESA in
# tools/apple-silicon/UserBuildConfig).
set -euo pipefail

BASE=${APPLE_MESA_BASE:-/mnt/HaikuWork/artifacts/mali-system-opengl-build/20260918T125722Z}
ROOT=${APPLE_MESA_ROOT:-/mnt/HaikuWork/apple-silicon/mesa}
ARCHIVE=${MESA_ARCHIVE:-/mnt/HaikuWork/cache/mesa-25.3.6.tar.xz}
ARCHIVE_SHA256=59217efeac3b64e7ced958324b9db7494f1e0741aeb22d780276514cc1b8f206
WORK=/mnt/HaikuWork
TOOLS=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
TREE=$(cd "$TOOLS/../../.." && pwd)
CROSS=$WORK/build/arm64/cross-tools-arm64/bin/aarch64-unknown-haiku
HOST=$ROOT/host
JOBS=${HAIKU_JOBS:-16}

export PATH=$HOST/bin:$WORK/toolchains/mesa-python/bin:$WORK/toolchains/host/usr/bin:$PATH
export TMPDIR=${TMPDIR:-$WORK/tmp}
unset PKG_CONFIG_PATH
mkdir -p "$ROOT" "$TMPDIR"

log() { printf '== %s\n' "$*"; }

host() {
	[ -x "$HOST/bin/asahi_clc" ] && return
	log "host compilers (asahi_clc, mesa_clc, vtn_bindgen2)"
	echo "$ARCHIVE_SHA256  $ARCHIVE" | sha256sum -c --quiet
	rm -rf "$ROOT/host-src" "$ROOT/host-build"
	mkdir -p "$ROOT/host-src"
	tar -xJf "$ARCHIVE" -C "$ROOT/host-src" --strip-components=1
	printf "[binaries]\nllvm-config = '/usr/lib/llvm-18/bin/llvm-config'\n" \
		> "$ROOT/host-native.ini"
	env -u CC -u CXX meson setup "$ROOT/host-build" "$ROOT/host-src" \
		--native-file "$ROOT/host-native.ini" --prefix="$HOST" --libdir=lib \
		--buildtype=debugoptimized --wrap-mode=nofallback \
		'-Dplatforms=[]' '-Dvulkan-drivers=[]' -Dglx=disabled -Dgbm=disabled \
		-Dgallium-va=disabled -Dglvnd=disabled -Dlibunwind=disabled \
		-Dlmsensors=disabled -Dvalgrind=disabled -Dbuild-tests=false \
		'-Dvideo-codecs=[]' '-Dgallium-drivers=[]' -Dtools=asahi \
		-Degl=disabled -Dgles1=disabled -Dgles2=disabled -Dopengl=false \
		-Dmesa-clc=enabled -Dinstall-mesa-clc=true -Dprecomp-compiler=enabled \
		-Dinstall-precomp-compiler=true -Dllvm=enabled -Dshared-llvm=enabled \
		'-Dstatic-libclc=[]' > "$ROOT/host-configure.log"
	ninja -C "$ROOT/host-build" -j"$JOBS" > "$ROOT/host-build.log"
	ninja -C "$ROOT/host-build" install > /dev/null
}

configure() {
	host
	if [ ! -d "$ROOT/mesa-25.3.6" ]; then
		cp -a "$BASE/mesa-25.3.6" "$ROOT/"
	fi
	local source=$ROOT/mesa-25.3.6
	if git -C "$source" apply --reverse --check "$TOOLS/mesa-haiku-asahi.patch" \
			2> /dev/null; then
		log "mesa-haiku-asahi.patch already applied"
	else
		log "applying mesa-haiku-asahi.patch"
		git -C "$source" apply "$TOOLS/mesa-haiku-asahi.patch"
	fi
	# a later cross file's options replace the base file's: the sysroot again
	cat > "$ROOT/agx-cross.ini" <<INI
[built-in options]
c_args = ['--sysroot=$BASE/sysroot', '-I$TREE/headers/private/graphics/apple_agx']
cpp_args = ['--sysroot=$BASE/sysroot', '-I$TREE/headers/private/graphics/apple_agx']
INI
	local reconfigure=()
	[ ! -f "$ROOT/build/build.ninja" ] || reconfigure=(--reconfigure)
	log "configure"
	meson setup "${reconfigure[@]}" "$ROOT/build" "$source" \
		--cross-file="$BASE/haiku-aarch64.ini" --cross-file="$ROOT/agx-cross.ini" \
		--prefix="$ROOT/install" --libdir=lib --buildtype=debugoptimized \
		--wrap-mode=nofallback \
		-Dplatforms=haiku -Dexpat=disabled -Dgallium-drivers=asahi,softpipe \
		-Dgallium-va=disabled '-Dvulkan-drivers=[]' -Dshader-cache=disabled \
		-Dgles1=disabled -Dgles2=enabled -Dopengl=true -Dgbm=disabled \
		-Dglx=disabled -Degl=enabled -Dglvnd=enabled -Dllvm=disabled \
		-Dvalgrind=disabled -Dbuild-tests=false '-Dtools=[]' -Dzstd=disabled \
		-Dzlib=disabled -Dxmlconfig=disabled -Dmesa-clc=system \
		-Dprecomp-compiler=system -Dspirv-tools=disabled \
		> "$ROOT/configure.log"
}

build() {
	[ -f "$ROOT/build/build.ninja" ] || configure
	log "build"
	ninja -C "$ROOT/build" -j"$JOBS" > "$ROOT/build.log" \
		|| { grep -m5 -B2 -A8 'error' "$ROOT/build.log"; exit 1; }
	"$CROSS-gcc" --sysroot="$BASE/sysroot" -O2 -g -fno-omit-frame-pointer \
		-ffp-contract=off -Wall -Wextra -Wno-unused-parameter -o "$ROOT/agxgl" "$TOOLS/agxgl.c" \
		-L"$BASE/glvnd-install/boot/system/lib" -lEGL -lGLESv2
	"$CROSS-g++" --sysroot="$BASE/sysroot" -O2 -Wall -o "$ROOT/wsswitch" \
		"$TOOLS/wsswitch.cpp" -lbe
}

collect() {
	log "collect: $ROOT/out/agx-mesa"
	local out=$ROOT/out/agx-mesa
	rm -rf "$out"
	mkdir -p "$out/lib"
	cp "$ROOT/build/src/egl/libEGL_mesa.so.0.0.0" "$out/lib/libEGL_asahi.so.0"
	local name
	for name in libEGL.so.1 libGLESv2.so.2 libGLdispatch.so.0 libOpenGL.so.0 \
			libGL.so.1; do
		cp -L "$BASE/glvnd-install/boot/system/lib/$name" "$out/lib/"
	done
	"$CROSS-strip" --strip-unneeded "$out"/lib/*
	cp "$ROOT/agxgl" "$ROOT/wsswitch" "$TOOLS/glbench.sh" "$TOOLS/glsoak.sh" "$out/"
	"$CROSS-strip" "$out/agxgl" "$out/wsswitch"
	vendor /boot/home/agx-mesa/lib/libEGL_asahi.so.0 > "$out/vendor.json"
	cat > "$out/run" <<'RUN'
#!/bin/sh
# run <program> [arguments]: the program with this directory's Mesa first
# (the asahi driver where apple_agx's device answers), then the system's
# (softpipe); HAIKU_AGX_DEVICE=none: the system's
here=/boot/home/agx-mesa
export LIBRARY_PATH=$here/lib:/boot/system/lib:/boot/system/non-packaged/lib:/boot/home/config/lib:/boot/home/config/non-packaged/lib
vendors=$here/vendor.json
for dir in /boot/home/config/non-packaged/add-ons/opengl/egl_vendor.d \
		/boot/home/config/add-ons/opengl/egl_vendor.d \
		/boot/system/non-packaged/add-ons/opengl/egl_vendor.d \
		/boot/system/add-ons/opengl/egl_vendor.d; do
	for file in "$dir"/*.json; do
		# the image's own asahi vendor (APPLE_AGX_MESA) is this one's twin
		case "$file" in *_mesa_asahi.json) continue ;; esac
		[ -f "$file" ] && vendors=$vendors:$file
	done
done
export __EGL_VENDOR_LIBRARY_FILENAMES=$vendors
exec "$@"
RUN
	chmod 755 "$out/run"
	ls -la "$out" "$out/lib"
}

vendor() {
	printf '{\n  "file_format_version": "1.0.0",\n  "ICD": {\n    "library_path": "%s"\n  }\n}\n' "$1"
}

# The library and its vendor file for the full Apple image: libglvnd reads
# the vendor files of a directory in name order, so 05_mesa_asahi.json
# comes before the image's 10_mesa_*.json.
image() {
	log "image: $ROOT/out/apple-image"
	local out=$ROOT/out/apple-image
	rm -rf "$out"
	mkdir -p "$out"
	cp "$ROOT/build/src/egl/libEGL_mesa.so.0.0.0" "$out/libEGL_asahi.so.0"
	"$CROSS-strip" --strip-unneeded "$out/libEGL_asahi.so.0"
	vendor /boot/system/non-packaged/lib/libEGL_asahi.so.0 > "$out/05_mesa_asahi.json"
	ls -la "$out"
}

case "${1:-all}" in
host) host ;;
configure) configure ;;
build) build ;;
collect) collect ;;
image) image ;;
all) configure; build; collect; image ;;
*) echo "usage: $0 [host|configure|build|collect|image|all]" >&2; exit 1 ;;
esac
