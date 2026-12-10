#!/bin/sh
# Versioned 4/8 MiB state layouts, page identity and transactional rejection.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
EXE=""
RUN=""
ARCH=""
STATIC=""
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; STATIC=-static; ARCH=-msse4.1; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
  x86_64*|i?86*) ARCH=-msse4.1 ;;
esac
TMP=${TMPDIR:-/tmp}/gsstate8.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include"
INC="$INC -I$ROOT/libretro/libretro-common/include -I$ROOT/3rdparty -I$ROOT/3rdparty/include"
build() {
  "$CC" -O2 -g -std=c89 -DNDEBUG -DPCSX2_CORE -Dinline=__inline__ $ARCH \
    -Wall -Wextra -Wno-unused-function -Werror=declaration-after-statement \
    -Werror=implicit-function-declaration $INC $STATIC $2 \
    "$DIR/main.c" "$ROOT/pcsx2/GS/GSStateFile.c" -o "$TMP/$1$EXE"
}
build check "${SANFLAGS:-}"
$RUN "$TMP/check$EXE"
if [ -z "$RUN" ] && [ -z "$EXE" ] && [ -z "${SANFLAGS:-}" ]; then
  build sanitized "-fsanitize=address,undefined -fno-sanitize-recover=all"
  "$TMP/sanitized"
fi
