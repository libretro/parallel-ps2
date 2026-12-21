#!/bin/sh
# device_frames.c (the device's frame contexts, command buffers,
# submissions and semaphores) against the Device code it replaces
# (main.cpp, from git): random runs, every call compared. Honours CC and
# CXX: a MinGW build runs under WINE, an AArch64 one under qemu. On the
# host it runs under ASan/UBSan too.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
CXX=${CXX:-c++}
EXE=""
RUN=""
HOST=1
LIBS="-lpthread"
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; HOST=0; LIBS=""; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && { HOST=0; RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu"; } ;;
esac
TMP=${TMPDIR:-/tmp}/granitedeviceframes.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

G=$ROOT/pcsx2/GS/parallel-gs/Granite
LC=$ROOT/libretro/libretro-common
INC="-I$DIR -I$G/vulkan -I$G/util -I$ROOT/pcsx2/GS/Renderers/Vulkan -I$LC/include -isystem $ROOT/3rdparty/vulkan-headers/include"
build() # $1 name, then flags
{
	name=$1; shift
	"$CC" -std=c89 -pedantic -Wall -Wextra -Wno-long-long "$@" $INC -c "$G/vulkan/device_frames.c" -o "$TMP/frames.o"
	"$CC" -std=c89 -pedantic -Wall -Wextra -Wno-long-long "$@" $INC -c "$G/util/slot_pool.c" -o "$TMP/slot.o"
	"$CC" "$@" $INC -c "$LC/rthreads/retro_eventcount.c" -o "$TMP/ec.o"
	"$CC" "$@" $INC -c "$LC/rthreads/rthreads.c" -o "$TMP/rthreads.o"
	"$CC" "$@" $INC -c "$LC/memmap/memalign.c" -o "$TMP/memalign.o"
	"$CXX" -std=c++17 -Wall "$@" $INC "$DIR/main.cpp" "$TMP/frames.o" "$TMP/slot.o" "$TMP/ec.o" "$TMP/rthreads.o" \
		"$TMP/memalign.o" -o "$TMP/$name$EXE" -static-libstdc++ -static-libgcc $LIBS
}

build granitedeviceframes -O2
$RUN "$TMP/granitedeviceframes$EXE"
if [ "$HOST" = 1 ]; then
	build granitedeviceframes_san -O1 -g -fsanitize=address,undefined -fno-sanitize-recover
	"$TMP/granitedeviceframes_san$EXE" 600
fi
