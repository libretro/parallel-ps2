#!/bin/sh
# Granite's buffers and images as C handles (buffer_create.h, image_make.h)
# over a fake owner and driver. CC/CXX/WINE pick another
# toolchain (WINE runs the result).
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
EXE=""
RUN=""
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
esac
TMP=${TMPDIR:-/tmp}/granitehandles.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

G=$ROOT/pcsx2/GS/parallel-gs/Granite
LC=$ROOT/libretro/libretro-common
INC="-I$G/vulkan -I$G/util -I$ROOT/pcsx2/GS/Renderers/Vulkan -I$LC/include -isystem $ROOT/3rdparty/vulkan-headers/include"
for f in vulkan/object_cache.c vulkan/buffer_create.c vulkan/image_make.c vulkan/image_create.c vulkan/image_format.c \
	vulkan/memory_select.c vulkan/memory_allocator.c vulkan/descriptor_set.c vulkan/pipeline_layout.c vulkan/descriptor_binder.c \
	vulkan/program_pipelines.c vulkan/render_pass.c vulkan/resource_layout.c util/insert_map.c util/flat_map.c; do
	"$CC" -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -DHAVE_THREADS $INC -c "$G/$f" -o "$TMP/$(basename "${f%.c}").o"
done
"$CC" -O2 -w -DHAVE_THREADS -I"$LC/include" -c "$LC/rthreads/rthreads.c" -o "$TMP/rthreads.o"
"$CC" -O2 -w -I"$LC/include" -c "$LC/memmap/memalign.c" -o "$TMP/memalign.o"
"$CC" -O2 -w $INC -c "$ROOT/pcsx2/GS/Renderers/Vulkan/GSVulkanHeap.c" -o "$TMP/heap.o"
"$CC" -std=c99 -Wall -Wextra -O2 -g -DHAVE_THREADS $INC -c "$DIR/main.c" -o "$TMP/t.o"
LIBS=-lpthread
case "$("$CC" -dumpmachine 2>/dev/null)" in *mingw*) LIBS="-static" ;; esac
"$CC" -o "$TMP/granitehandles$EXE" "$TMP"/*.o $LIBS
${DEBUGGER:-} $RUN "$TMP/granitehandles$EXE"
