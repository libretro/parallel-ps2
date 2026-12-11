#!/bin/sh
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
python3 "$DIR/generate.py" "$TMP/test.c"
CC=${CC:-cc}
RUN=""
case "$("$CC" -dumpmachine)" in
 *mingw*) RUN="${WINE:-wine}" ;;
 aarch64*) [ "$(uname -m)" = aarch64 ] || RUN="qemu-aarch64 -L /usr/aarch64-linux-gnu" ;;
esac
"$CC" -std=c89 -pedantic -Wall -Wextra -Werror -O2 ${SANFLAGS:-} "$TMP/test.c" -o "$TMP/test.exe"
$RUN "$TMP/test.exe"
