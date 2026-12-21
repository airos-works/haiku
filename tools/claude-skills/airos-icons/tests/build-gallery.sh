#!/bin/sh
# Build assets/IconGallery.cpp with the air/OS SDK, to look at icons in real
# controls: build-gallery.sh <x86_64|arm64> <output directory>
set -e
here=$(cd "$(dirname "$0")/.." && pwd)
. "${AIROS_SDK:-/data1/airos/sdk}/$1/env.sh"
mkdir -p "$2/icons"
cd "$2"
tool="python3 $here/scripts/airicon.py"
for name in folder-open content-save undo redo magnify trash-can cog; do
	$tool get $name -o icons/$name.svg
done
$tool badge microphone --color '#DC3C30' -o icons/badge.svg
cp "$here/assets/examples/app-journal.svg" icons/app.svg
$tool build icons/*.svg --header IconData.h
headers=$SYSROOT/boot/system/develop/headers
"${CROSS}g++" --sysroot="$SYSROOT" -O2 -Wall -Werror -Wno-multichar -I. \
	-I"$here/assets" -I"$headers/private/interface" \
	-I"$headers/private/shared" "$here/assets/IconGallery.cpp" \
	-o IconGallery -lshared -lbe
# a program without its signature hangs when its window opens
echo 'resource app_signature "application/x-vnd.airOS-IconGallery";' > app.rdef
"$TOOLS/rc/rc" -o app.rsrc app.rdef
"$TOOLS/xres" -o IconGallery app.rsrc
echo "$2/IconGallery"
