#!/bin/sh
# The command buffer's state in C (Granite/vulkan/cmdbuf.h, pipeline_compile.c)
# against the C++ it replaced (reference.hpp, from git).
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
TMP=${TMPDIR:-/tmp}/granitecmdbuf.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

G=$ROOT/pcsx2/GS/parallel-gs/Granite
INC="-I$DIR -I$G/vulkan -I$G/util -I$ROOT/pcsx2/GS/Renderers/Vulkan -I$ROOT/libretro/libretro-common/include \
	-isystem $ROOT/3rdparty/vulkan-headers/include"
for f in cmdbuf.c pipeline_compile.c pipeline_hash.c pipeline_build.c program_pipelines.c command_record.c descriptor_binder.c draw_state.c buffer_block.c buffer_pool.c; do
	"$CC" -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 $INC -c "$G/vulkan/$f" -o "$TMP/${f%.c}.o"
done
for f in insert_map.c flat_map.c; do
	"$CC" -O2 $INC -c "$G/util/$f" -o "$TMP/${f%.c}.o"
done
"$CC" -O2 -I"$ROOT/libretro/libretro-common/include" -c "$ROOT/libretro/libretro-common/memmap/memalign.c" -o "$TMP/memalign.o"
"$CXX" -std=c++17 -O2 -Wall $INC -c "$DIR/main.cpp" -o "$TMP/t.o"
"$CXX" -o "$TMP/granitecmdbuf$EXE" "$TMP/t.o" "$TMP/pipeline_compile.o" "$TMP/pipeline_hash.o" "$TMP/pipeline_build.o" "$TMP/program_pipelines.o" \
	"$TMP/insert_map.o" "$TMP/flat_map.o" "$TMP/memalign.o" "$TMP/cmdbuf.o" "$TMP/command_record.o" \
	"$TMP/descriptor_binder.o" "$TMP/draw_state.o" "$TMP/buffer_block.o" "$TMP/buffer_pool.o" \
	-static-libstdc++ -static-libgcc
$RUN "$TMP/granitecmdbuf$EXE"
