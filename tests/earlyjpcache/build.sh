#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
CC=${CC:-cc}
RUN="";STATIC=""
case "$("$CC" -dumpmachine)" in
 *mingw*) STATIC=-static; [ "$(uname -s)" != Linux ] || RUN="${WINE:-wine}" ;;
 aarch64*) [ "$(uname -m)" = aarch64 ] || RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
esac
FLAGS="${SANFLAGS:-}"
[ -z "${SANITIZER:-}" ] || FLAGS="-fsanitize=$SANITIZER -fno-sanitize-recover=all"
"$CC" -std=c89 -O2 -Wall -Wextra -Werror -pedantic -Wno-unused-function -Wno-long-long $FLAGS "$DIR/main.c" "$ROOT/patch_manager/ttt/cache_loader.c" $STATIC -o "$TMP/test.exe"
$RUN "$TMP/test.exe"
