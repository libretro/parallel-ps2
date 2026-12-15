#!/bin/sh
# The games' fixes (GS/Renderers/HW/GSHwHack.c) held to the C++ they
# replace (reference.cpp, the old GSHwHack.cpp kept as it was) on random
# draw and move states: what each fix returns and skips, what it leaves
# in the renderer, the targets and the vertices, and every call it makes
# to the renderer, texture cache and device. The C built as C89.
# Sanitized on Linux x86, and for mingw-w64 and AArch64 when CC and CXX
# are those. Runnable from ANY directory.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include"
INC="$INC -I$ROOT/libretro/libretro-common/include -I$ROOT/3rdparty -I$ROOT/3rdparty/include"
CC=${CC:-cc}
CXX=${CXX:-c++}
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
TMP=${TMPDIR:-/tmp}/gshwhack.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

CF="-O1 -g -DNDEBUG -DPCSX2_CORE -fno-strict-aliasing $ARCH $SAN"
C89W=""
"$CC" --version 2>/dev/null | grep -q clang && C89W=-Wno-c99-extensions
HWHACK=${GSHWHACK_C:-$ROOT/pcsx2/GS/Renderers/HW/GSHwHack.c}
"$CC" $CF -std=c89 -pedantic -Wall -Wextra -Wno-long-long -Wno-variadic-macros -Wno-unused-function \
	-Werror=declaration-after-statement $C89W -Dinline=__inline__ $INC -I"$ROOT/pcsx2/GS/Renderers/HW" \
	-c "$HWHACK" -o "$TMP/c_GSHwHack.o" 2> "$TMP/c.log" || { cat "$TMP/c.log"; exit 1; }
grep -E "GSHwHack\.c:[0-9]+:[0-9]+: (warning|error)" "$TMP/c.log" && exit 1
for u in GS/Renderers/HW/GSTCSurface GS/Renderers/HW/GSTCDirtyMultiISA GS/Renderers/Common/GSDirtyRect GS/GSPsm GS/GSTables GS/GSUtil \
	GS/GSLocalMemoryMaps GS/GSPage2Tile GS/Renderers/Common/GSFlatMap GS/Renderers/Common/GSBuddy GS/GSOffset; do
	"$CC" $CF -std=gnu99 -w $INC -c "$ROOT/pcsx2/$u.c" -o "$TMP/c_$(basename "$u").o"
done
LC="$ROOT/libretro/libretro-common"
for u in memmap/memalign encodings/encoding_xxh3 features/features_cpu time/rtime compat/compat_strl; do
	"$CC" $CF -w -I"$LC/include" -c "$LC/$u.c" -o "$TMP/c_lc_$(basename "$u").o"
done
"$CXX" $CF -std=c++17 -w $INC -c "$DIR/reference.cpp" -o "$TMP/ref.o"
"$CXX" $CF -std=c++17 -Wall -Wno-class-memaccess -Wno-invalid-offsetof $INC -c "$DIR/driver.cpp" -o "$TMP/driver.o"
"$CXX" $SAN $LDSTATIC "$TMP/driver.o" "$TMP/ref.o" "$TMP"/c_*.o -o "$TMP/gshwhack$EXE"
$RUN "$TMP/gshwhack$EXE" ${GSHWHACK_N:-}
