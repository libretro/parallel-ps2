#!/bin/sh
# A draw's texture's source looked up
# (GS/Renderers/HW/GSTCSourceLookup.c) held to the C++ it replaces
# (reference.cpp, kept as it was) on random lookups over random sources
# and targets, in two worlds. The C built as C89. Sanitized on Linux x86; mingw-w64 and AArch64 when CC and
# CXX are those. Runnable from ANY directory.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
LC="$ROOT/libretro/libretro-common"
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include"
INC="$INC -I$LC/include -I$ROOT/3rdparty -I$ROOT/3rdparty/include"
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
TMP=${TMPDIR:-/tmp}/gstcsourcelookup.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

CF="-O1 -g -DNDEBUG -DPCSX2_CORE $ARCH $SAN"
C89W=""
"$CC" --version 2>/dev/null | grep -q clang && C89W=-Wno-c99-extensions
"$CC" $CF -std=c89 -pedantic -Wall -Wextra -Wno-long-long -Wno-variadic-macros -Wno-unused-function \
	-Werror=declaration-after-statement $C89W -Dinline=__inline__ $INC \
	-c "$ROOT/pcsx2/GS/Renderers/HW/GSTCSourceLookup.c" -o "$TMP/c_lookup.o" 2> "$TMP/c.log" || { cat "$TMP/c.log"; exit 1; }
grep -E "GSTCSource(Lookup\.c|s\.h):[0-9]+:[0-9]+: (warning|error)" "$TMP/c.log" && exit 1
for u in GS/Renderers/HW/GSTCSourceMap GS/Renderers/HW/GSTargetBudget GS/Renderers/HW/GSTCTranslate GS/GSLocalMemory GS/GSAlphaRange GS/GSWrappedMemory GS/Renderers/HW/GSTCTargets GS/Renderers/Common/GSScratch GS/GSPsm GS/GSTables GS/GSUtil GS/Renderers/Common/GSDirtyRect GS/Renderers/Common/GSFastList GS/Renderers/HW/GSObjectPool GS/GSLocalMemoryMaps GS/GSPage2Tile GS/Renderers/Common/GSFlatMap GS/Renderers/Common/GSBuddy GS/GSOffset; do
	"$CC" $CF -std=gnu99 -w $INC -c "$ROOT/pcsx2/$u.c" -o "$TMP/c_$(basename "$u").o"
done
# (the depth lookup is the test's)
"$CC" $CF -std=gnu99 -w $INC -Dgs_tc_lookup_depth_source=gs_tc_lookup_depth_source_unused \
	-c "$ROOT/pcsx2/GS/Renderers/HW/GSTCSources.c" -o "$TMP/c_GSTCSources.o"
# (its source pages set are the test's)
"$CC" $CF -std=gnu99 -w $INC -Dgs_tc_source_set_pages=gs_tc_source_set_pages_unused \
	-c "$ROOT/pcsx2/GS/Renderers/HW/GSTCSurface.c" -o "$TMP/c_GSTCSurface.o"
# (its dirty rectangles, built per tier in the core)
"$CC" $CF -std=gnu99 -w $INC -c "$ROOT/pcsx2/GS/Renderers/HW/GSTCDirtyMultiISA.c" -o "$TMP/c_GSTCDirty.o"
for u in encodings/encoding_xxh3 features/features_cpu time/rtime compat/compat_strl memmap/memalign; do
	"$CC" $CF -w -I"$LC/include" -c "$LC/$u.c" -o "$TMP/c_$(basename "$u").o"
done
"$CXX" $CF -std=c++17 -w $INC -c "$DIR/reference.cpp" -o "$TMP/ref.o"
"$CXX" $CF -std=c++17 -Wall -Wno-unused-function -Wno-class-memaccess -Wno-missing-field-initializers $INC -c "$DIR/driver.cpp" -o "$TMP/driver.o"
"$CXX" $SAN $LDSTATIC "$TMP/driver.o" "$TMP/ref.o" "$TMP"/c_*.o -o "$TMP/gstcsourcelookup$EXE"
$RUN "$TMP/gstcsourcelookup$EXE" ${GSTCSOURCELOOKUP_N:-}
