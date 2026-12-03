#!/bin/sh
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
LC="$ROOT/libretro/libretro-common"
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include -I$ROOT/3rdparty/include -I$LC/include"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
EXE=
case "$(uname -s 2>/dev/null)" in
  MINGW*|MSYS*|CYGWIN*) EXE=.exe ;;
esac
"$CC" -std=gnu89 -O1 -g -D__LIBRETRO__ -D__SWITCH2__ -DHAVE_LIBNX -DHAVE_THREADS $INC \
  "$DIR/main.c" "$ROOT/pcsx2/VirtualMemory.c" "$LC/memmap/memalign.c" \
  "$LC/memmap/memmap.c" -o "$TMP/switch2memory$EXE"
"$TMP/switch2memory$EXE"
