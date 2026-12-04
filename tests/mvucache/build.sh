#!/bin/sh
# The arm64 microVU with its code cache refused and given (main.c).
# pcsx2/arm64/aVU.c emits arm64 code, so it builds on any host; the code
# is never run. CI's SANFLAGS pass through; x86-64 Linux defaults to
# ASan+UBSan.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
EXE=""
RUN=""
SAN="${SANFLAGS:-}"
STATIC=""
ARCH=""
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; STATIC=-static; ARCH=-msse4.1; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
  x86_64*linux*) ARCH=-msse4.1; [ -z "$SAN" ] && SAN="-fsanitize=address,undefined -fno-sanitize-recover=all" ;;
  *) ARCH=-msse4.1 ;;
esac
TMP=${TMPDIR:-/tmp}/mvucache.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include -I$ROOT/libretro/libretro-common/include -I$ROOT/3rdparty -I$ROOT/3rdparty/include"
C89="-std=c89 -D_GNU_SOURCE -D__LIBRETRO__ -DPCSX2_CORE -Wno-comment -Wall -Wno-unused-function -Werror=declaration-after-statement -Werror=implicit-function-declaration -DNDEBUG $ARCH"
for src in "$ROOT/pcsx2/arm64/aVU.c" "$ROOT/pcsx2/arm64/a64emit.c" "$ROOT/pcsx2/arm64/AsmHelpers.c" \
	"$ROOT/libretro/libretro-common/memmap/memalign.c" "$DIR/main.c"; do
	"$CC" $C89 -O1 -g -w $SAN $INC -c "$src" -o "$TMP/$(basename "$src" .c).o"
done
"$CC" $SAN $STATIC -o "$TMP/mvucache$EXE" "$TMP"/*.o -lm
env -u TMPDIR $RUN "$TMP/mvucache$EXE"
