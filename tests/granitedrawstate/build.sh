#!/bin/sh
# The flush before a draw or a dispatch in C (Granite/vulkan/draw_state.c)
# against the command buffer code it replaced (reference.hpp, from git).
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
TMP=${TMPDIR:-/tmp}/granitedrawstate.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

G=$ROOT/pcsx2/GS/parallel-gs/Granite
INC="-I$DIR -I$G/vulkan -I$G/util -I$ROOT/pcsx2/GS/Renderers/Vulkan -I$ROOT/libretro/libretro-common/include \
	-isystem $ROOT/3rdparty/vulkan-headers/include"
"$CC" -std=c89 -pedantic -Wall -Wextra -O2 $INC -c "$G/vulkan/draw_state.c" -o "$TMP/c.o"
"$CXX" -std=c++17 -O2 -Wall -Wno-unused-function $INC -c "$DIR/main.cpp" -o "$TMP/t.o"
"$CXX" -o "$TMP/granitedrawstate$EXE" "$TMP/t.o" "$TMP/c.o" -static-libstdc++ -static-libgcc
$RUN "$TMP/granitedrawstate$EXE"
