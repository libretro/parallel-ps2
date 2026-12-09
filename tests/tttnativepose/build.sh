#!/bin/sh
# Synthetic poses only: no disc, BIOS or captured game payload.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
CC=${CC:-cc}
RUN=""
STATIC=""
case "$("$CC" -dumpmachine)" in
 *mingw*)
  STATIC=-static
  [ "$(uname -s)" != Linux ] || RUN="${WINE:-wine}"
  ;;
 aarch64*) [ "$(uname -m)" = aarch64 ] || RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
esac
FLAGS="${SANFLAGS:-}"
[ -z "${SANITIZER:-}" ] || FLAGS="-fsanitize=$SANITIZER -fno-sanitize-recover=all"
for MATRIX_FLAGS in "" "-DTTT_POSE_NO_SIMD"; do
 "$CC" -std=c89 -pedantic -Wall -Wextra -Werror -Wno-unused-function -O1 -g $STATIC $FLAGS $MATRIX_FLAGS -ffp-contract=off "$DIR/main.c" "$DIR/../../patch_manager/ttt/native_pose.c" -lm -o "$TMP/test.exe"
 $RUN "$TMP/test.exe"
done
