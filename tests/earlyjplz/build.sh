#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
CC=${CC:-cc};RUN="";STATIC=""
case "$("$CC" -dumpmachine)" in
 *mingw*) STATIC=-static; [ "$(uname -s)" != Linux ] || RUN="${WINE:-wine}" ;;
 aarch64*) [ "$(uname -m)" = aarch64 ] || RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
esac
"$CC" -std=c89 -O2 -Wall -Wextra -Werror -Wno-unused-function -pedantic -Wno-long-long ${SANFLAGS:-} "$DIR/main.c" "$DIR/../../patch_manager/patch_manager.c" "$DIR/../../patch_manager/ttt/early_fps.c" $STATIC -o "$TMP/test.exe"
$RUN "$TMP/test.exe"
