#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
SAN=${SANFLAGS:-}
EXE=""
RUN=""
STATIC=""
case "$($CC -dumpmachine)" in
  *mingw*) EXE=.exe; STATIC=-static; [ "$(uname -s)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
  x86_64*linux*) [ -n "$SAN" ] || SAN="-fsanitize=address,undefined -fno-sanitize-recover=all" ;;
esac
$CC -std=c89 -O1 -g -Wall -Wextra -Werror $SAN $STATIC -I"$ROOT" -I"$ROOT/libretro/libretro-common/include" "$DIR/main.c" -o "$TMP/test$EXE"
$RUN "$TMP/test$EXE"
