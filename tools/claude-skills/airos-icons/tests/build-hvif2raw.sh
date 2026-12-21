#!/bin/sh
# Build hvif2raw, which draws icons with the system's own renderer on a Linux
# host. Needs a configured build directory in which libbe_build was built
# (jam -q libbe_build.so).
#	build-hvif2raw.sh <build directory> <output>
set -e
top=$(cd "$(dirname "$0")/../../../.." && pwd)
lib="$(cd "$1" && pwd)/objects/linux/lib"
cd "$top"
g++ -w -O1 "tools/claude-skills/airos-icons/tests/hvif2raw.cpp" -o "$2" \
	-DHAIKU_HOST_PLATFORM_LINUX -DHAIKU_BUILD_COMPATIBILITY_H \
	-Iheaders/build -Iheaders/build/os -Iheaders/build/os/kernel \
	-Iheaders/build/os/interface -Iheaders/build/os/support \
	-Iheaders/build/os/app -Iheaders/build/os/storage \
	-Iheaders/build/config_headers \
	-L"$lib" -l:libbe_build.so -l:libroot_build.so -Wl,-rpath,"$lib"
