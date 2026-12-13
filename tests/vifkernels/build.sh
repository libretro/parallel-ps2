#!/bin/sh
# Every generic VIF unpack kernel at each ISA level the host can run,
# against the SSE4.1 kernels. See main.c. x86-64 only.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
SANFLAGS="${SANFLAGS:-}"
[ -n "$SANITIZER" ] && SANFLAGS="-fsanitize=$SANITIZER"

echo "== VIF unpack kernels at every ISA level =="
case "$("$CC" -dumpmachine 2>/dev/null)" in
  x86_64*|amd64*) ;;
  *) echo "  skipped: the emitted code is x86-64"; exit 0 ;;
esac
EXE=""
RUN=""
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; SANFLAGS="$SANFLAGS -static"; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
esac
INC="-I $ROOT -I $ROOT/pcsx2 -I $ROOT/common -I $ROOT/common/include -I $ROOT/3rdparty/include -I $ROOT/libretro/libretro-common/include"
OBJ="$DIR/.obj"
rm -rf "$OBJ" && mkdir -p "$OBJ"
# Non-PIE: the dynarec addresses the VIF state abs32 or rip-relative,
# as it can where the core maps its code arena near the image.
PIE="-fno-pie"
LPIE="-no-pie"
case "$("$CC" -dumpmachine 2>/dev/null)" in *mingw*) PIE=""; LPIE="" ;; esac
FLAGS="-std=gnu89 -O1 -g -D__LIBRETRO__ $PIE $SANFLAGS"
"$CC" $FLAGS -w $INC -c "$ROOT/pcsx2/x86/newVif_UnpackSSE.c" -o "$OBJ/unpack.o"
"$CC" $FLAGS -Wall -Wno-unused-function $INC -c "$DIR/main.c" -o "$OBJ/main.o"
"$CC" $SANFLAGS $LPIE -o "$DIR/vifkernels_test$EXE" "$OBJ"/*.o
rm -rf "$OBJ"
# EERUN runs the binary under an emulator (tests/eesse2gate).
$RUN ${EERUN:-} "$DIR/vifkernels_test$EXE"
rm -f "$DIR/vifkernels_test$EXE"
