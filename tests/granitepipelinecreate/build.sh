#!/bin/sh
# granite_pipeline_create (Granite/vulkan/program_pipelines.c) against the end
# of the command buffer's pipeline builds it replaced (reference.hpp, from
# git), through a fake driver and a program's real table.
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
TMP=${TMPDIR:-/tmp}/granitepipelinecreate.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

G=$ROOT/pcsx2/GS/parallel-gs/Granite
INC="-I$DIR -I$G/vulkan -I$G/util -I$ROOT/pcsx2/GS/Renderers/Vulkan -I$ROOT/libretro/libretro-common/include \
	-isystem $ROOT/3rdparty/vulkan-headers/include"
"$CC" -std=c89 -pedantic -Wall -Wextra -O2 $INC -c "$G/vulkan/program_pipelines.c" -o "$TMP/c.o"
"$CC" -std=c89 -O2 $INC -c "$G/vulkan/pipeline_hash.c" -o "$TMP/h.o"
"$CC" -std=c89 -O2 $INC -c "$G/util/insert_map.c" -o "$TMP/i.o"
"$CC" -std=c89 -O2 $INC -c "$G/util/flat_map.c" -o "$TMP/f.o"
"$CC" -O2 $INC -c "$ROOT/libretro/libretro-common/memmap/memalign.c" -o "$TMP/m.o"
"$CXX" -std=c++17 -O2 -Wall -Wno-unused-function $INC -c "$DIR/main.cpp" -o "$TMP/t.o"
"$CXX" -o "$TMP/granitepipelinecreate$EXE" "$TMP/t.o" "$TMP/c.o" "$TMP/h.o" "$TMP/i.o" "$TMP/f.o" "$TMP/m.o" \
	-static-libstdc++ -static-libgcc
$RUN "$TMP/granitepipelinecreate$EXE"
