#!/bin/sh
# Granite's device allocator in C (Granite/vulkan/memory_allocator.c)
# against the C++ DeviceAllocator it replaced (allocator_ref/, cut from
# git), both on the core's heap (GS/Renderers/Vulkan/GSVulkanHeap.c), over
# a fake Vulkan device that hands out memory and records every call made
# of it: six memory layouts, buffers and images of every mode and type,
# frees, maps and unmaps, garbage collection and budgets. Same answers,
# same driver calls in the same order.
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
TMP=${TMPDIR:-/tmp}/graniteallocator.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

G=$ROOT/pcsx2/GS/parallel-gs/Granite
# (allocator_ref first: its memory_allocator.hpp and device.hpp are the
# reference's)
INC="-I$DIR/allocator_ref -I$G/vulkan -I$G/util -I$ROOT/pcsx2/GS/parallel-gs/gs -I$ROOT/tests/ref_granite_cxx -I$ROOT/pcsx2/GS/Renderers/Vulkan \
	-I$ROOT/libretro/libretro-common/include -isystem $ROOT/3rdparty/vulkan-headers/include"
"$CC" -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 $INC -c "$G/vulkan/memory_allocator.c" -o "$TMP/c.o"
"$CC" -O2 $INC -c "$ROOT/pcsx2/GS/Renderers/Vulkan/GSVulkanHeap.c" -o "$TMP/heap.o"
"$CXX" -std=c++17 -O2 $INC -c "$DIR/allocator_ref/memory_allocator.cpp" -o "$TMP/ref.o"
"$CXX" -std=c++17 -O2 -Wall $INC -c "$DIR/allocator_equiv.cpp" -o "$TMP/t.o"
"$CXX" -o "$TMP/graniteallocator$EXE" "$TMP/t.o" "$TMP/c.o" "$TMP/heap.o" "$TMP/ref.o" -static-libstdc++ -static-libgcc
$RUN "$TMP/graniteallocator$EXE"
