#!/bin/sh
# The render passes' compute work in C (gs/pgs_dispatch.c) against the
# GSRenderer methods it replaced (reference.hpp, from git), both recorded
# into this test's own command sink. CC/CXX/WINE pick another toolchain.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
CXX=${CXX:-c++}
EXE=""
RUN=""
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
esac
TMP=${TMPDIR:-/tmp}/pgsdispatch.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

P=$ROOT/pcsx2/GS/parallel-gs
G=$P/Granite
LC=$ROOT/libretro/libretro-common
INC="-I$DIR -I$P/gs -I$G/vulkan -I$G/util -I$ROOT/pcsx2/GS/Renderers/Vulkan -I$LC/include \
	-isystem $ROOT/3rdparty/vulkan-headers/include"
"$CC" -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 $INC -c "$P/gs/pgs_dispatch.c" -o "$TMP/dispatch.o"
"$CC" -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 $INC -c "$P/gs/pgs_bind.c" -o "$TMP/bind.o"
for f in pgs_util.c pgs_scanout.c pgs_backbuffer.c pgs_clut.c; do
	"$CC" -O2 -w $INC -c "$P/gs/$f" -o "$TMP/${f%.c}.o"
done
"$CC" -O2 -w $INC -c "$G/vulkan/pipeline_build.c" -o "$TMP/pipeline_build.o"
"$CXX" -std=c++17 -O2 -Wall -Wno-unused-function $INC -c "$DIR/main.cpp" -o "$TMP/t.o"
"$CXX" -o "$TMP/pgsdispatch$EXE" "$TMP"/*.o -static-libstdc++ -static-libgcc
$RUN "$TMP/pgsdispatch$EXE"
