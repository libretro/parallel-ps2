#!/bin/sh
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
CC=${CC:-cc}
FLAGS="${SANFLAGS:-}"
[ -z "${SANITIZER:-}" ] || FLAGS="$FLAGS -fsanitize=$SANITIZER -fno-sanitize-recover=all"
RUN=""
STATIC=""
case "$("$CC" -dumpmachine)" in
 *mingw*) STATIC=-static; [ "$(uname -s)" != Linux ] || RUN="${WINE:-wine}" ;;
 aarch64*) [ "$(uname -m)" = aarch64 ] || RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
esac
for MATH_FLAGS in "" "-DTTT_VU1_SCALAR"; do
"$CC" -std=c89 $MATH_FLAGS -pedantic -Wall -Wextra -Werror -Wno-unused-function -O2 -g $STATIC $FLAGS -fno-fast-math -ffp-contract=off -frounding-math "$DIR/main.c" -o "$TMP/test.exe"
$RUN "$TMP/test.exe"

done
