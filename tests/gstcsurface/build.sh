#!/bin/sh
# The texture cache's surfaces, sources, source regions and palette keys
# (GS/Renderers/HW/GSTCSurface.c) and the dirty rectangle list (Common/GSDirtyRect.c) held to the C++ they
# replace (reference.cpp, kept as it was) on random targets and random
# operations on them. The C built as C89. Sanitized on Linux x86, and for
# mingw-w64 and AArch64 when CC and CXX are those. Runnable from ANY
# directory.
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
TMP=${TMPDIR:-/tmp}/gstcsurface.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

CF="-O1 -g -DNDEBUG -DPCSX2_CORE $ARCH $SAN"
C89W=""
"$CC" --version 2>/dev/null | grep -q clang && C89W=-Wno-c99-extensions
for u in GS/Renderers/HW/GSTCSurface GS/Renderers/HW/GSTCDirtyMultiISA GS/Renderers/Common/GSDirtyRect; do
	"$CC" $CF -std=c89 -pedantic -Wall -Wextra -Wno-long-long -Wno-variadic-macros -Wno-unused-function \
		-Werror=declaration-after-statement $C89W -Dinline=__inline__ $INC \
		-c "$ROOT/pcsx2/$u.c" -o "$TMP/c_$(basename "$u").o" 2> "$TMP/c.log" || { cat "$TMP/c.log"; exit 1; }
	grep -E "(GSTCSurface|GSTCDirtyMultiISA|GSDirtyRect)\.[ch]:[0-9]+:[0-9]+: (warning|error)" "$TMP/c.log" && exit 1
done
for u in GS/GSPsm GS/GSTables GS/GSUtil GS/GSLocalMemoryMaps GS/GSPage2Tile GS/Renderers/Common/GSFlatMap GS/Renderers/Common/GSBuddy GS/GSOffset; do
	"$CC" $CF -std=gnu99 -w $INC -c "$ROOT/pcsx2/$u.c" -o "$TMP/c_$(basename "$u").o"
done
"$CXX" $CF -std=c++17 -w $INC -c "$DIR/reference.cpp" -o "$TMP/ref.o"
"$CXX" $CF -std=c++17 -w $INC -c "$DIR/reference_source.cpp" -o "$TMP/ref_source.o"
LC="$ROOT/libretro/libretro-common"
"$CC" $CF -w -I"$LC/include" -c "$LC/memmap/memalign.c" -o "$TMP/c_memalign.o"
"$CC" $CF -w -I"$LC/include" -c "$LC/encodings/encoding_xxh3.c" -o "$TMP/c_xxh3.o"
"$CC" $CF -w -I"$LC/include" -c "$LC/features/features_cpu.c" -o "$TMP/c_features_cpu.o"
"$CC" $CF -w -I"$LC/include" -c "$LC/time/rtime.c" -o "$TMP/c_rtime.o"
"$CC" $CF -w -I"$LC/include" -c "$LC/compat/compat_strl.c" -o "$TMP/c_strl.o"
"$CXX" $CF -std=c++17 -Wall -Wno-class-memaccess -Wno-invalid-offsetof $INC -c "$DIR/driver.cpp" -o "$TMP/driver.o"
"$CXX" $SAN $LDSTATIC "$TMP/driver.o" "$TMP/ref.o" "$TMP/ref_source.o" "$TMP"/c_*.o -o "$TMP/gstcsurface$EXE"
$RUN "$TMP/gstcsurface$EXE" ${GSTCSURFACE_N:-}
