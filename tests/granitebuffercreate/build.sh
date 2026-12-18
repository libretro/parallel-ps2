#!/bin/sh
# Buffer and image creation in C (Granite/vulkan/buffer_create.c, image_make.c) against the
# Device::create_buffer code it replaced (reference.hpp), both over the C
# allocator and a fake driver.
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
TMP=${TMPDIR:-/tmp}/granitebuffercreate.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

G=$ROOT/pcsx2/GS/parallel-gs/Granite
INC="-I$DIR -I$G/vulkan -I$G/util -I$ROOT/pcsx2/GS/Renderers/Vulkan -I$ROOT/libretro/libretro-common/include \
	-isystem $ROOT/3rdparty/vulkan-headers/include"
for f in buffer_create.c image_make.c memory_select.c image_create.c image_format.c memory_allocator.c; do
	"$CC" -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 $INC -c "$G/vulkan/$f" -o "$TMP/${f%.c}.o"
done
"$CC" -O2 $INC -c "$ROOT/pcsx2/GS/Renderers/Vulkan/GSVulkanHeap.c" -o "$TMP/heap.o"
"$CXX" -std=c++17 -O2 -Wall -Wno-unused-function $INC -c "$DIR/main.cpp" -o "$TMP/t.o"
"$CXX" -o "$TMP/granitebuffercreate$EXE" "$TMP/t.o" "$TMP/buffer_create.o" "$TMP/image_make.o" "$TMP/memory_select.o" "$TMP/image_create.o" \
	"$TMP/image_format.o" "$TMP/memory_allocator.o" "$TMP/heap.o" -static-libstdc++ -static-libgcc
$RUN "$TMP/granitebuffercreate$EXE"
