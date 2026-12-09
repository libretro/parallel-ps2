#!/bin/sh
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
LC="$ROOT/libretro/libretro-common"
GC="-Wl,--gc-sections"
case "$(uname -s)" in Darwin*) GC="-Wl,-dead_strip" ;; esac
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include -I$ROOT/3rdparty/include -I$LC/include"
${CC:-cc} -std=gnu89 -O1 -g -Werror=declaration-after-statement \
 -ffunction-sections -fdata-sections -D__LIBRETRO__ -DHAVE_MMAP -msse4.1 $INC \
 "$DIR/main.c" "$ROOT/pcsx2/Memory.c" "$ROOT/pcsx2/IopMem.c" \
 "$ROOT/pcsx2/VirtualMemory.c" "$LC/memmap/memalign.c" "$LC/memmap/memmap.c" \
 $GC -o "$TMP/test"
"$TMP/test"
