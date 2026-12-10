#!/bin/sh
# The pipeline counter attributes only known compiler-worker names.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
CC=${CC:-cc}
CXX=${CXX:-$(printf '%s' "$CC" | sed 's/gcc$/g++/;s/clang$/clang++/;s/cc$/c++/')}
RUN=""; STATIC=""
case "$("$CC" -dumpmachine)" in
 *mingw*) STATIC=-static; [ "$(uname -s)" != Linux ] || RUN="${WINE:-wine}" ;;
 aarch64*) [ "$(uname -m)" = aarch64 ] || RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
esac
"$CC" -std=c89 -pedantic -Wall -Wextra -Werror -O2 ${SANFLAGS:-} $STATIC "$DIR/main.c" -o "$TMP/test.exe"
$RUN "$TMP/test.exe"
"$CXX" -std=c++17 -pedantic -Wall -Wextra -Werror -O2 ${SANFLAGS:-} $STATIC -x c++ "$DIR/main.c" -o "$TMP/test-cpp.exe"
$RUN "$TMP/test-cpp.exe"
