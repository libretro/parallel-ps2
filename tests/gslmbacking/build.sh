#!/bin/sh
# Explicit backing ownership, real aliases, rejection and failed-init cleanup.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
EXE=""; RUN=""; ARCH=""; STATIC=""
case "$("$CC" -dumpmachine 2>/dev/null)" in
 *mingw*) EXE=.exe; STATIC=-static; ARCH=-msse4.1; [ "$(uname -s)" = Linux ] && RUN="${WINE:-wine}" ;;
 aarch64*) [ "$(uname -m)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
 x86_64*|i?86*) ARCH=-msse4.1 ;;
esac
TMP=${TMPDIR:-/tmp}/gslmbacking.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include"
INC="$INC -I$ROOT/libretro/libretro-common/include -I$ROOT/3rdparty -I$ROOT/3rdparty/include"
build() {
 FLAGS="-O2 -g -std=c89 -D_GNU_SOURCE -DNDEBUG -DPCSX2_CORE -Dinline=__inline__ $ARCH $2"
 FLAGS="$FLAGS -Wall -Wextra -Wno-unused-function -Werror=declaration-after-statement -Werror=implicit-function-declaration -ffunction-sections -fdata-sections"
 "$CC" $FLAGS $INC -c "$ROOT/pcsx2/GS/GSLocalMemory.c" -o "$TMP/local.o"
 "$CC" $FLAGS $INC -c "$ROOT/pcsx2/GS/GSTables.c" -o "$TMP/tables.o"
 "$CC" $FLAGS $INC -c "$ROOT/pcsx2/GS/GSPsm.c" -o "$TMP/psm.o"
 "$CC" $FLAGS $INC -DGSAllocateWrappedMemory=gs_test_allocate_real -DGSFreeWrappedMemory=gs_test_free_real \
  -c "$ROOT/pcsx2/GS/GSWrappedMemory.c" -o "$TMP/wrapped.o"
 "$CC" $FLAGS $INC $STATIC "$DIR/main.c" "$TMP/local.o" "$TMP/wrapped.o" "$TMP/tables.o" "$TMP/psm.o" -Wl,--gc-sections -o "$TMP/$1$EXE"
}
build check "${SANFLAGS:-}"
$RUN "$TMP/check$EXE"
if [ -z "$RUN" ] && [ -z "$EXE" ] && [ -z "${SANFLAGS:-}" ]; then
 build sanitized "-fsanitize=address,undefined -fno-sanitize-recover=all"
 "$TMP/sanitized"
fi
