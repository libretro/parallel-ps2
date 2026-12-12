#!/bin/sh
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
CC=${CC:-cc}
RUN=""; STATIC=""
case "$("$CC" -dumpmachine)" in
 *mingw*) RUN="${WINE:-wine}"; STATIC=-static ;;
 aarch64*) [ "$(uname -m)" = aarch64 ] || RUN="qemu-aarch64 -L /usr/aarch64-linux-gnu" ;;
esac
"$CC" -std=c89 -pedantic -Wall -Wextra -Werror -Wno-long-long -O2 ${SANFLAGS:-} $STATIC -I"$ROOT" -I"$ROOT/libretro" -I"$ROOT/patch_manager" "$DIR/driver.c" "${PATCH_MANAGER_SOURCE:-$ROOT/patch_manager/patch_manager.c}" "$ROOT/patch_manager/ttt/early_fps.c" -o "$TMP/test.exe"
$RUN "$TMP/test.exe"
