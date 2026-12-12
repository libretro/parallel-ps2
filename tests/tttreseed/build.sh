#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
RUN=""
STATIC=""
case "$("$CC" -dumpmachine)" in
 *mingw*) RUN="${WINE:-wine}"; STATIC=-static ;;
 aarch64*) [ "$(uname -m)" = aarch64 ] || { RUN="${QEMU:-qemu-aarch64}"; STATIC=-static; } ;;
esac
FLAGS="${SANFLAGS:-}"
[ -z "${SANITIZER:-}" ] || FLAGS="-fsanitize=$SANITIZER -fno-sanitize-recover=all"
"$CC" $STATIC $FLAGS -std=c89 -pedantic -Wall -Wextra -Werror -Wno-long-long "$DIR/main.c" "$ROOT/patch_manager/patch_manager.c" "$ROOT/patch_manager/ttt/early_fps.c" -lm -o "$TMP/test.exe"
$RUN "$TMP/test.exe"
