#!/bin/sh
set -eu
cd "$(dirname "$0")"
build="${TMPDIR:-/tmp}/rr5-gsdx-view-$$"
trap 'rm -f "$build"' EXIT
${CC:-cc} -std=c89 -pedantic-errors -Wall -Wextra -Werror driver.c -o "$build"
"$build"

root=$(CDPATH= cd -- ../.. && pwd)
arch=""
case "$(${CC:-cc} -dumpmachine)" in x86_64*|i?86*) arch="-msse4.1";; esac
${CC:-cc} -O2 -std=c89 -Wall -Wextra -Werror $arch ${SANFLAGS:-} \
 -DRR5_TEST_CULL_KERNEL -DPCSX2_CORE -Dinline=__inline__ \
 -I"$root" -I"$root/pcsx2" -I"$root/common" -I"$root/common/include" \
 -I"$root/3rdparty" -I"$root/3rdparty/include" -I"$root/libretro/libretro-common/include" \
 driver.c -o "$build"
"$build"
