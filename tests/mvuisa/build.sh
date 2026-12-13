#!/bin/sh
# VU1 micro programs through the x86 microVU at every ISA level the host
# can run, against the SSE4.1 level. See main.c.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
SANFLAGS="${SANFLAGS:-}"
[ -n "$SANITIZER" ] && SANFLAGS="-fsanitize=$SANITIZER"

echo "== VU1 micro programs through x86 microVU at every ISA level =="
case "$("$CC" -dumpmachine 2>/dev/null)" in
  x86_64*|amd64*) ;;
  *) echo "  skipped: the emitted code is x86-64"; exit 0 ;;
esac
EXE=""
RUN=""
# Non-PIE: the recompiler addresses VU state abs32 or rip-relative, as it
# can where the core maps its code arena near the image.
PIE="-fno-pie"
LPIE="-no-pie"
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; PIE=""; LPIE="-static"; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
esac
INC="-I $ROOT -I $ROOT/pcsx2 -I $ROOT/common -I $ROOT/common/include -I $ROOT/3rdparty/include -I $ROOT/libretro/libretro-common/include"
OBJ="$DIR/.obj"
rm -rf "$OBJ" && mkdir -p "$OBJ"
FLAGS="-std=gnu89 -O1 -g -D__LIBRETRO__ $PIE $SANFLAGS"
for c in x86/microVU VUops x86/iCore; do
	"$CC" $FLAGS -w $INC -c "$ROOT/pcsx2/$c.c" -o "$OBJ/$(basename $c).o"
done
"$CC" $FLAGS -w -frounding-math $INC -c "$ROOT/pcsx2/ps2float.c" -o "$OBJ/ps2float.o"
"$CC" $FLAGS -Wall -Wno-unused-function $INC -c "$DIR/main.c" -o "$OBJ/main.o"
"$CC" $FLAGS -Wall -c "$DIR/stubs.c" -o "$OBJ/stubs.o"
"$CC" $FLAGS -w $INC -c "$ROOT/libretro/libretro-common/memmap/memalign.c" -o "$OBJ/memalign.o"
"$CC" $SANFLAGS $LPIE -o "$DIR/mvuisa_test$EXE" "$OBJ"/*.o -lm
rm -rf "$OBJ"
# EERUN runs the binary under an emulator (tests/eesse2gate).
$RUN ${EERUN:-} "$DIR/mvuisa_test$EXE"
rm -f "$DIR/mvuisa_test$EXE"
