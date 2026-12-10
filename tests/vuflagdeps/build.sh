#!/bin/sh
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
CC=${CC:-cc}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
RUN=""
STATIC=""
FLAGS="${SANFLAGS:-}"
[ -z "${SANITIZER:-}" ] || FLAGS="$FLAGS -fsanitize=$SANITIZER -fno-sanitize-recover=all"
case "$("$CC" -dumpmachine)" in
 *mingw*) STATIC=-static; [ "$(uname -s)" != Linux ] || RUN="${WINE:-wine}" ;;
 aarch64*) [ "$(uname -m)" = aarch64 ] || RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
esac
"$CC" -std=c89 -pedantic -Wall -Wextra -Werror -O2 -g $STATIC $FLAGS "$DIR/main.c" -o "$TMP/test.exe"
$RUN "$TMP/test.exe"

# Execute generated ARM code when an ARM compiler/runtime is available.
# Keep JIT execution separate from the sanitized analysis walk above.
A64CC=""
A64RUN=""
case "$("$CC" -dumpmachine)" in
 aarch64*) A64CC="$CC"; A64RUN="$RUN" ;;
 *mingw*) ;;
 *) if command -v aarch64-linux-gnu-gcc >/dev/null 2>&1 && command -v qemu-aarch64 >/dev/null 2>&1; then
     A64CC=aarch64-linux-gnu-gcc; A64RUN="qemu-aarch64 -L /usr/aarch64-linux-gnu"
    fi ;;
esac
if [ -n "$A64CC" ]; then
 ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
 INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include -I$ROOT/libretro/libretro-common/include -I$ROOT/3rdparty -I$ROOT/3rdparty/include"
 for src in "$ROOT/pcsx2/arm64/aVU.c" "$ROOT/pcsx2/arm64/a64emit.c" "$ROOT/pcsx2/arm64/AsmHelpers.c" \
   "$ROOT/libretro/libretro-common/memmap/memalign.c" "$DIR/recompiler.c"; do
  "$A64CC" -std=gnu89 -O1 -g -w -D_GNU_SOURCE -D__LIBRETRO__ -DPCSX2_CORE $INC -c "$src" -o "$TMP/$(basename "$src" .c).o"
 done
 "$A64CC" -o "$TMP/jit" "$TMP"/*.o -lm
 $A64RUN "$TMP/jit"
fi
