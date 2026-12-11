#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
CC=${CC:-cc}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
RUN=""; STATIC=""; SAN=1
case "$("$CC" -dumpmachine)" in
 *mingw*) STATIC=-static; SAN=0; [ "$(uname -s)" != Linux ] || RUN="${WINE:-wine}" ;;
esac
"$CC" $STATIC -std=c89 -pedantic -Wall -Wextra -Werror -O2 "$DIR/main.c" -o "$TMP/test.exe"
$RUN "$TMP/test.exe"
if [ "$SAN" = 1 ]; then
 "$CC" -std=c89 -pedantic -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all "$DIR/main.c" -o "$TMP/san"
 "$TMP/san"
fi

ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
# The helper oracle above also runs on cross compilers. Native builds can
# additionally exercise the real scanout on a supplied built core.
case "$(uname -s)" in
 Darwin) DEFAULT_CORE="$ROOT/pcsx2_libretro.dylib"; LIBS=""; EXPORT="" ;;
 MINGW*|MSYS*|CYGWIN*) DEFAULT_CORE="$ROOT/pcsx2_libretro.dll"; LIBS=""; EXPORT="" ;;
 *) DEFAULT_CORE="$ROOT/pcsx2_libretro.so"; LIBS=-ldl; EXPORT=-rdynamic ;;
esac
CORE=${LRPS2_CORE:-$DEFAULT_CORE}
if [ -n "$RUN" ] || [ ! -f "$CORE" ]; then exit 0; fi
"$CC" -O2 -std=c89 -I"$ROOT/libretro/libretro-common/include" "$DIR/packet.c" $LIBS -o "$TMP/packet"
"$CC" -O2 -std=c99 -I"$ROOT/tests/vknegotiate" -I"$ROOT/libretro/libretro-common/include" -isystem "$ROOT/3rdparty/vulkan-headers/include" "$ROOT/tests/vknegotiate/main.c" $LIBS $EXPORT -o "$TMP/front"
for lines in 480 483; do
 for circuit in 1 2 3; do
  RUN_DIR="$TMP/run-$lines-$circuit"
  mkdir -p "$RUN_DIR"
  "$TMP/packet" "$RUN_DIR/bios.bin" "$circuit" "$lines"
  LRPS2_BIOS="$RUN_DIR/bios.bin" VN_RENDERER=paraLLEl-GS VN_IDLE_BIOS=1 VN_FRAMES=40 VN_DUMP=40 VN_DUMP_DIR="$RUN_DIR" "$TMP/front" "$CORE" "$RUN_DIR" v2 > "$RUN_DIR/log" 2>&1 || { cat "$RUN_DIR/log"; exit 1; }
  python3 "$DIR/check_image.py" "$RUN_DIR/40.ppm"
 done
done
