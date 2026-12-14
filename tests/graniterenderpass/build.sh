#!/bin/sh
# Granite's render passes in C (Granite/vulkan/render_pass.c) against the
# RenderPass constructor they replaced (render_pass_reference.hpp, cut
# from git), through a fake vkCreateRenderPass2 that writes down the whole
# description: one to eight attachments, every mix of clear, load and
# store. The same description from both, VK_NULL_HANDLE from both when
# the driver refuses.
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
TMP=${TMPDIR:-/tmp}/graniterenderpass.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

G=$ROOT/pcsx2/GS/parallel-gs/Granite
INC="-I$G/vulkan -I$G/util -I$ROOT/pcsx2/GS/Renderers/Vulkan -I$ROOT/libretro/libretro-common/include \
	-isystem $ROOT/3rdparty/vulkan-headers/include"
"$CC" -std=c89 -pedantic -Wall -Wextra -O2 $INC -c "$G/vulkan/render_pass.c" -o "$TMP/c.o"
"$CXX" -std=c++17 -O2 -Wall $INC -c "$DIR/main.cpp" -o "$TMP/t.o"
"$CXX" -o "$TMP/graniterenderpass$EXE" "$TMP/t.o" "$TMP/c.o" -static-libstdc++ -static-libgcc
$RUN "$TMP/graniterenderpass$EXE"
