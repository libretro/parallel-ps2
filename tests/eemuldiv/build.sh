#!/bin/sh
# The x86 EE recompiler's integer divides, emitted and run, against the
# interpreter. Covers the constant-folded paths (PCSX2/pcsx2#15252).
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
SANFLAGS="${SANFLAGS:-}"
[ -n "$SANITIZER" ] && SANFLAGS="-fsanitize=$SANITIZER"

echo "== EE recompiler DIV/DIVU/DIV1/DIVU1, emitted and run =="
case "$(uname -m 2>/dev/null)" in
  x86_64|amd64|AMD64) ;;
  *) echo "  skipped: the emitted code is x86-64"; exit 0 ;;
esac
case "$(uname -s 2>/dev/null)" in
  MINGW*|MSYS*|CYGWIN*) EXE=.exe ;;
  *)                    EXE="" ;;
esac

INC="-I $ROOT -I $ROOT/pcsx2 -I $ROOT/common -I $ROOT/common/include -I $ROOT/3rdparty/include -I $ROOT/libretro/libretro-common/include"
OBJ="$DIR/.obj"
rm -rf "$OBJ" && mkdir -p "$OBJ"
"$CC" -std=gnu89 -O2 -g -w -D__LIBRETRO__ $SANFLAGS $INC -c "$ROOT/pcsx2/x86/ix86-32/iR5900MultDiv.c" -o "$OBJ/multdiv.o"
"$CC" -std=gnu89 -O2 -g -Wall -Wno-unused-function -D__LIBRETRO__ $SANFLAGS $INC -c "$DIR/main.c" -o "$OBJ/main.o"
"$CC" $SANFLAGS -o "$DIR/eemuldiv$EXE" "$OBJ/main.o" "$OBJ/multdiv.o"
"$DIR/eemuldiv$EXE"
