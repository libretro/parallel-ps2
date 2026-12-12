#!/bin/sh
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
CC=${CC:-cc}
RUN=""
STATIC=""
case "$("$CC" -dumpmachine)" in
 *mingw*) STATIC=-static; [ "$(uname -s)" != Linux ] || RUN="${WINE:-wine}" ;;
 aarch64*) [ "$(uname -m)" = aarch64 ] || RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
esac
FLAGS="${SANFLAGS:-}"
[ -n "${SANITIZER:-}" ] && FLAGS="-fsanitize=$SANITIZER -fno-sanitize-recover=all"
"$CC" $STATIC -std=gnu89 -O1 -g -D__LIBRETRO__ -Werror=declaration-after-statement \
 $FLAGS -I"$ROOT" -I"$ROOT/libretro" -I"$ROOT/libretro/libretro-common/include" \
 "$DIR/main.c" "$ROOT/patch_manager/patch_manager.c" "$ROOT/patch_manager/ttt/early_fps.c" -o "$TMP/test.exe"
$RUN "$TMP/test.exe"
