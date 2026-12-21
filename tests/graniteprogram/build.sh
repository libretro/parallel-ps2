#!/bin/sh
# A Granite program's pipelines in C (Granite/vulkan/program_pipelines.c)
# against the C++ program they replaced (program_reference.hpp, cut from
# git): lookups, adds, staging, taking, reserving, and every pipeline
# destroyed the same, in the same order.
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
TMP=${TMPDIR:-/tmp}/graniteprogram.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

G=$ROOT/pcsx2/GS/parallel-gs/Granite
INC="-I$DIR -I$ROOT/tests/graniteinsertmap -I$G/vulkan -I$G/util -I$ROOT/pcsx2/GS/parallel-gs/gs -I$ROOT/tests/ref_granite_cxx -I$ROOT/pcsx2/GS/Renderers/Vulkan -I$ROOT/libretro/libretro-common/include \
	-isystem $ROOT/3rdparty/vulkan-headers/include"
"$CC" -std=c89 -pedantic -Wall -Wextra -O2 $INC -c "$G/vulkan/program_pipelines.c" -o "$TMP/c.o"
"$CC" -std=c89 -O2 $INC -c "$G/util/insert_map.c" -o "$TMP/i.o"
"$CC" -std=c89 -O2 $INC -c "$G/util/flat_map.c" -o "$TMP/f.o"
"$CXX" -std=c++17 -O2 -Wall $INC -c "$DIR/main.cpp" -o "$TMP/t.o"
"$CXX" -o "$TMP/graniteprogram$EXE" "$TMP/t.o" "$TMP/c.o" "$TMP/i.o" "$TMP/f.o" -static-libstdc++ -static-libgcc
$RUN "$TMP/graniteprogram$EXE"
