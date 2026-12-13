#!/bin/sh
# C89 physical-byte regression for indexed writes into colour targets.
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
GCLINK=-Wl,--gc-sections
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *apple*) GCLINK=-Wl,-dead_strip ;;
  *mingw*) EXE=.exe; ARCH=-msse4.1; LDSTATIC=-static; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
  x86_64*linux*) ARCH=-msse4.1; [ -z "$SAN" ] && SAN="-fsanitize=address,undefined -fno-sanitize-recover=all" ;;
  *) case "$(uname -m 2>/dev/null)" in x86_64|i?86) ARCH=-msse4.1 ;; esac ;;
esac
TMP=${TMPDIR:-/tmp}/gstcindexedbyte.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

CF="-O1 -g -DNDEBUG -DPCSX2_CORE $ARCH $SAN"
C89W=""
"$CC" --version 2>/dev/null | grep -q clang && C89W=-Wno-c99-extensions
"$CC" $CF -std=c89 -pedantic -Wall -Wextra -Wno-long-long -Wno-variadic-macros -Wno-unused-function \
	-Werror=declaration-after-statement $C89W -Dinline=__inline__ $INC \
	-c "$ROOT/pcsx2/GS/Renderers/HW/GSTCTranslate.c" -o "$TMP/c_translate.o" 2> "$TMP/c.log" || { cat "$TMP/c.log"; exit 1; }
grep -E "GSTCTranslate\.[ch]:[0-9]+:[0-9]+: (warning|error)" "$TMP/c.log" && exit 1
for u in GS/GSPsm GS/GSTables GS/GSUtil GS/Renderers/Common/GSFlatMap GS/Renderers/Common/GSDirtyRect; do
	"$CC" $CF -std=gnu99 -w $INC -c "$ROOT/pcsx2/$u.c" -o "$TMP/c_$(basename "$u").o"
done
for u in encodings/encoding_xxh3 features/features_cpu time/rtime compat/compat_strl; do
	"$CC" $CF -w -I"$LC/include" -c "$LC/$u.c" -o "$TMP/c_$(basename "$u").o"
done
"$CC" $CF -std=c89 -Dinline=__inline__ $INC -c "$DIR/bytes.c" -o "$TMP/test.o"
"$CC" $SAN $LDSTATIC "$TMP/test.o" "$TMP"/c_*.o -o "$TMP/gstcindexedbyte$EXE"
$RUN "$TMP/gstcindexedbyte$EXE"
"$CC" $CF -std=c89 -Dinline=__inline__ -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables -fno-unwind-tables $INC -c "$DIR/fallback.c" -o "$TMP/fallback.o"
"$CC" $SAN $LDSTATIC $GCLINK "$TMP/fallback.o" -o "$TMP/fallback$EXE"
$RUN "$TMP/fallback$EXE"
