#!/bin/sh
# The texture cache's hash cache (GS/Renderers/HW/GSTCHashCache.c), built
# as C89, checked against a model: entries found by key at a fixed
# address, references, ageing, the purge by count and by bytes oldest
# first, never an entry in use, and every texture given back once.
# Sanitized on Linux x86; mingw-w64 and AArch64 when CC is one of those.
# Runnable from ANY directory.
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
TMP=${TMPDIR:-/tmp}/gstchash.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

C89W=""
"$CC" --version 2>/dev/null | grep -q clang && C89W=-Wno-c99-extensions
C89="-std=c89 -pedantic -Wall -Wextra -Wno-long-long -Wno-variadic-macros -Wno-unused-function"
C89="$C89 -Werror=declaration-after-statement $C89W -Dinline=__inline__"
CF="-O1 -g -DNDEBUG -DPCSX2_CORE $ARCH $SAN"
for f in "$ROOT/pcsx2/GS/Renderers/HW/GSTCHashCache.c" "$DIR/main.c"; do
	"$CC" $CF $C89 $INC -c "$f" -o "$TMP/$(basename "$f" .c).o" 2> "$TMP/c.log" || { cat "$TMP/c.log"; exit 1; }
	grep -E "(GSTCHashCache\.[ch]|main\.c):[0-9]+:[0-9]+: (warning|error)" "$TMP/c.log" && exit 1
done
"$CC" $CF -std=gnu99 -w $INC -c "$ROOT/pcsx2/GS/Renderers/Common/GSStableMap.c" -o "$TMP/map.o"
"$CC" $CF -std=gnu99 -w $INC -c "$ROOT/pcsx2/GS/Renderers/HW/GSObjectPool.c" -o "$TMP/pool.o"
"$CC" $CF -std=gnu99 -w $INC -c "$LC/memmap/memalign.c" -o "$TMP/memalign.o"
"$CC" $CF $LDSTATIC -o "$DIR/gstchash_test$EXE" "$TMP"/*.o
$RUN "$DIR/gstchash_test$EXE"
