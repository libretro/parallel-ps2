#!/bin/sh
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TMP=${TMPDIR:-/tmp}/switch2gs.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

CC=${CC:-cc}
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include"
INC="$INC -I$ROOT/libretro/libretro-common/include -I$ROOT/3rdparty -I$ROOT/3rdparty/include"
FLAGS="-O1 -DNDEBUG -DPCSX2_CORE -DGS_TEST_SINGLE_VRAM -ffunction-sections -fdata-sections"
case "$("$CC" -dumpmachine)" in
	x86_64*linux*) FLAGS="$FLAGS -msse4.1 -mno-avx -mno-avx2 -DGS_DS_INTERPRET -fsanitize=address,undefined -fno-sanitize-recover=all" ;;
esac
for src in "$DIR/main.c" "$ROOT/pcsx2/GS/GSClut.c" "$ROOT/pcsx2/GS/GSTables.c" \
	"$ROOT/pcsx2/GS/GSWrappedMemory.c" "$ROOT/pcsx2/GS/Renderers/SW/GSDrawScanline.c" \
	"$ROOT/libretro/libretro-common/memmap/memalign.c"; do
	obj="$TMP/$(basename "$src" .c).o"
	"$CC" -std=gnu99 $FLAGS $INC -c "$src" -o "$obj"
done
"$CC" $FLAGS -Wl,--gc-sections "$TMP"/*.o -o "$TMP/switch2gs"
"$TMP/switch2gs"
SANFLAGS="${SANFLAGS:-} -DGS_TEST_SINGLE_VRAM" sh "$ROOT/tests/gslmxfer/build.sh"
