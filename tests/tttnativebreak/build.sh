#!/bin/sh
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
CC=${CC:-cc}
RUN=""
ARCH="-msse4.1"
STATIC=""
case "$("$CC" -dumpmachine)" in
 *mingw*) STATIC=-static; [ "$(uname -s)" != Linux ] || RUN="${WINE:-wine}" ;;
 aarch64*) ARCH=""; [ "$(uname -m)" = aarch64 ] || RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
esac
FLAGS="${SANFLAGS:-}"
[ -z "${SANITIZER:-}" ] || FLAGS="-fsanitize=$SANITIZER -fno-sanitize-recover=all"
"$CC" -std=gnu89 -O1 -g -ffunction-sections -fdata-sections -Werror=declaration-after-statement $ARCH $FLAGS \
 -I"$ROOT" -I"$ROOT/pcsx2" -I"$ROOT/pcsx2/x86" -I"$ROOT/common" -I"$ROOT/common/include" \
 -I"$ROOT/libretro/libretro-common/include" -I"$ROOT/3rdparty" -I"$ROOT/3rdparty/include" \
 "$DIR/main.c" "$ROOT/pcsx2/R5900OpcodeImpl.c" -Wl,--gc-sections $STATIC -lm -o "$TMP/test.exe"
$RUN "$TMP/test.exe"
