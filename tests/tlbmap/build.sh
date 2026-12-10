#!/bin/sh
# TLB entries to vtlb mappings, COP0.c and vtlb.c linked for real against
# stubs: see main.c.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
SANFLAGS="${SANFLAGS:-}"
CC=${CC:-cc}
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include -I$ROOT/3rdparty/include -I$ROOT/libretro/libretro-common/include"
EXE=
case "$(uname -s 2>/dev/null)" in
  MINGW*|MSYS*|CYGWIN*) EXE=.exe ;;
esac
CFLAGS="-std=gnu89 -O1 -g -w $SANFLAGS $INC -D__LIBRETRO__ -DHAVE_MMAP -msse4.1"

"$CC" $CFLAGS -o "$DIR/tlbmap$EXE" "$DIR/main.c" "$DIR/stubs.c" "$ROOT/pcsx2/COP0.c" "$ROOT/pcsx2/vtlb.c"
"$DIR/tlbmap$EXE"
