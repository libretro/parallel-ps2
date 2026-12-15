#!/bin/sh
# The texture cache as a whole (gs_tc, GS/Renderers/HW/GSTCCache.c) held
# to what the C++ cache it replaced did, on random targets, sources and
# operations against a model. All C, built as C89. Sanitized on Linux
# x86; mingw-w64 and AArch64 when CC is those. Runnable from ANY
# directory.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
LC="$ROOT/libretro/libretro-common"
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include"
INC="$INC -I$LC/include -I$ROOT/3rdparty -I$ROOT/3rdparty/include"
CC=${CC:-cc}
SAN="${SANFLAGS:-}"
EXE=""
RUN=""
ARCH=""
LDSTATIC=""
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; ARCH=-msse4.1; LDSTATIC=-static; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
  x86_64*linux*) ARCH=-msse4.1; [ -z "$SAN" ] && SAN="-fsanitize=address,undefined -fno-sanitize-recover=all" ;;
  *) case "$(uname -m 2>/dev/null)" in x86_64|i?86) ARCH=-msse4.1 ;; esac ;;
esac
TMP=${TMPDIR:-/tmp}/gstccache.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

CF="-O1 -g -DNDEBUG -DPCSX2_CORE $ARCH $SAN"
C89W=""
"$CC" --version 2>/dev/null | grep -q clang && C89W=-Wno-c99-extensions
C89="-std=c89 -pedantic -Wall -Wextra -Wno-long-long -Wno-variadic-macros -Wno-unused-function -Werror=declaration-after-statement $C89W -Dinline=__inline__"
# (the cache and the driver as C89, warnings errors)
"$CC" $CF $C89 $INC -c "$ROOT/pcsx2/GS/Renderers/HW/GSTCCache.c" -o "$TMP/c_cache.o" 2> "$TMP/c.log" || { cat "$TMP/c.log"; exit 1; }
grep -E "GSTCCache\.[ch]:[0-9]+:[0-9]+: (warning|error)" "$TMP/c.log" && exit 1
"$CC" $CF $C89 $INC -c "$DIR/driver.c" -o "$TMP/driver.o" 2> "$TMP/d.log" || { cat "$TMP/d.log"; exit 1; }
grep -E "driver\.c:[0-9]+:[0-9]+: (warning|error)" "$TMP/d.log" && exit 1
# (the rest of the cache, real)
for f in "$ROOT"/pcsx2/GS/Renderers/HW/GSTC*.c; do
	# GSTCHost.c binds the cache to the HW renderer; the driver is its host
	case "$f" in */GSTCCache.c|*/GSTCHost.c) continue ;; esac
	"$CC" $CF -std=gnu99 -w $INC -c "$f" -o "$TMP/c_$(basename "$f" .c).o" &
done
for u in GS/Renderers/HW/GSTargetBudget GS/Renderers/HW/GSObjectPool GS/GSLocalMemory GS/GSAlphaRange GS/GSWrappedMemory GS/Renderers/Common/GSScratch GS/GSPsm GS/GSTables GS/GSUtil GS/Renderers/Common/GSDirtyRect GS/Renderers/Common/GSFastList GS/Renderers/Common/GSStableGroup GS/Renderers/Common/GSStableMap GS/GSLocalMemoryMaps GS/GSPage2Tile GS/Renderers/Common/GSFlatMap GS/Renderers/Common/GSBuddy GS/GSOffset; do
	"$CC" $CF -std=gnu99 -w $INC -c "$ROOT/pcsx2/$u.c" -o "$TMP/c_$(basename "$u").o" &
done
for u in encodings/encoding_xxh3 features/features_cpu time/rtime compat/compat_strl memmap/memalign; do
	"$CC" $CF -w -I"$LC/include" -c "$LC/$u.c" -o "$TMP/l_$(basename "$u").o" &
done
# (all at once; a failed one leaves its object missing, and the link says)
wait
"$CC" $SAN $LDSTATIC "$TMP/driver.o" "$TMP"/c_*.o "$TMP"/l_*.o -lm -o "$TMP/gstccache$EXE"
$RUN "$TMP/gstccache$EXE" ${GSTCCACHE_N:-}
