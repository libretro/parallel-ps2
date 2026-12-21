#!/bin/sh
# Granite's descriptor sets in C (Granite/vulkan/descriptor_set.c) against
# the C++ they replaced (descriptor_ref/, cut from git, over a stand-in
# device), through a fake Vulkan device that writes down every call: set
# layouts of every binding type, bindless ones, sets handed out per thread
# and frame past many pools, frames begun and counts changed, bindless
# ranges written and reset, the driver refusing now and then. The same
# sets and ranges, the same driver calls in the same order.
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
TMP=${TMPDIR:-/tmp}/granitedescriptors.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

G=$ROOT/pcsx2/GS/parallel-gs/Granite
INC="-I$DIR/descriptor_ref -I$G/vulkan -I$G/util -I$ROOT/pcsx2/GS/parallel-gs/gs -I$ROOT/tests/ref_granite_cxx -I$ROOT/pcsx2/GS/Renderers/Vulkan -I$ROOT/libretro/libretro-common/include \
	-isystem $ROOT/3rdparty/vulkan-headers/include"
"$CC" -std=c89 -pedantic -Wall -Wextra -O2 $INC -c "$G/vulkan/descriptor_set.c" -o "$TMP/c.o"
"$CXX" -std=c++17 -O2 $INC -c "$DIR/descriptor_ref/descriptor_set.cpp" -o "$TMP/ref.o"
"$CXX" -std=c++17 -O2 -Wall $INC -c "$DIR/main.cpp" -o "$TMP/t.o"
"$CC" -O2 -I"$ROOT/libretro/libretro-common/include" -c "$ROOT/libretro/libretro-common/memmap/memalign.c" -o "$TMP/memalign.o"
"$CXX" -o "$TMP/granitedescriptors$EXE" "$TMP/t.o" "$TMP/c.o" "$TMP/ref.o" "$TMP/memalign.o" -static-libstdc++ -static-libgcc
$RUN "$TMP/granitedescriptors$EXE"
