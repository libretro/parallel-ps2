#!/bin/sh
# Granite's upload block pool in C (Granite/vulkan/buffer_pool.c) against
# the C++ BufferPool it replaced (pool_ref/, cut from git, over a stand-in
# device whose buffers are ids): blocks requested, carved, unmapped and
# given back, bursts past the kept limits, resets. The same blocks handed
# out, the same pieces carved, the same buffers made and destroyed in the
# same order.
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
TMP=${TMPDIR:-/tmp}/granitebufferpool.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

G=$ROOT/pcsx2/GS/parallel-gs/Granite
INC="-I$DIR/pool_ref -I$G/vulkan -I$G/util -I$ROOT/pcsx2/GS/parallel-gs/gs -I$ROOT/tests/ref_granite_cxx -I$ROOT/pcsx2/GS/Renderers/Vulkan -I$ROOT/libretro/libretro-common/include \
	-isystem $ROOT/3rdparty/vulkan-headers/include"
"$CC" -std=c89 -pedantic -Wall -Wextra -O2 $INC -c "$G/vulkan/buffer_pool.c" -o "$TMP/c.o"
"$CXX" -std=c++17 -O2 $INC -c "$DIR/pool_ref/buffer_pool.cpp" -o "$TMP/ref.o"
"$CXX" -std=c++17 -O2 -Wall $INC -c "$DIR/main.cpp" -o "$TMP/t.o"
"$CXX" -o "$TMP/granitebufferpool$EXE" "$TMP/t.o" "$TMP/c.o" "$TMP/ref.o" -static-libstdc++ -static-libgcc
$RUN "$TMP/granitebufferpool$EXE"
