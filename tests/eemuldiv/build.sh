#!/bin/sh
# The x86 EE recompiler's multiplies and divides, emitted and run with the
# real register allocator, against the interpreter.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
SANFLAGS="${SANFLAGS:-}"
[ -n "$SANITIZER" ] && SANFLAGS="-fsanitize=$SANITIZER"

echo "== EE recompiler mult/div, HI/LO moves and MMI divides, emitted and run =="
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
# The real register allocator, so values held in x86 and XMM registers
# take the paths a block takes.
for c in x86/ix86-32/iR5900MultDiv x86/ix86-32/iR5900Move x86/iMMI x86/ix86-32/iR5900Templates x86/ix86-32/iCore-32 x86/iCore; do
	"$CC" -std=gnu89 -O2 -g -w -D__LIBRETRO__ $SANFLAGS $INC -c "$ROOT/pcsx2/$c.c" -o "$OBJ/$(basename $c).o"
done
"$CC" -std=gnu89 -O2 -g -Wall -Wno-unused-function -D__LIBRETRO__ $SANFLAGS $INC -c "$DIR/main.c" -o "$OBJ/main.o"
"$CC" $SANFLAGS -o "$DIR/eemuldiv$EXE" "$OBJ"/*.o
# EERUN runs the binary under an emulator (tests/eesse2gate).
${EERUN:-} "$DIR/eemuldiv$EXE"
