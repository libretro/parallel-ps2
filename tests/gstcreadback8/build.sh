#!/bin/sh
# Explicit lower/upper targets whose packed TEX0 bytes are identical.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
ARCH=""; RUN=""; STATIC=""
case "$("$CC" -dumpmachine)" in
 *mingw*) ARCH=-msse4.1; STATIC=-static; [ "$(uname -s)" != Linux ] || RUN="${WINE:-wine}" ;;
 aarch64*) [ "$(uname -m)" = aarch64 ] || RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
 x86_64*|i?86*) ARCH=-msse4.1 ;;
esac
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include -I$ROOT/3rdparty -I$ROOT/3rdparty/include -I$ROOT/libretro/libretro-common/include"
FLAGS="-O2 -g -std=c89 -D_GNU_SOURCE -DPCSX2_CORE -DNDEBUG -Dinline=__inline__ $ARCH ${SANFLAGS:-}"
FLAGS="$FLAGS -Wall -Wextra -Wno-unused-function -Werror=declaration-after-statement -Werror=implicit-function-declaration"
for unit in GS/GSTables GS/GSPsm GS/GSUtil GS/Renderers/HW/GSTCReadback GS/Renderers/Common/GSFastList; do
 "$CC" $FLAGS $INC -ffunction-sections -fdata-sections -c "$ROOT/pcsx2/$unit.c" -o "$TMP/$(basename "$unit").o"
done
"$CC" $FLAGS $INC -ffunction-sections -fdata-sections -c "$ROOT/libretro/libretro-common/memmap/memalign.c" -o "$TMP/memalign.o"
"$CC" $FLAGS $INC $STATIC "$DIR/main.c" "$TMP"/*.o -Wl,--gc-sections -lm -o "$TMP/test.exe"
$RUN "$TMP/test.exe"
