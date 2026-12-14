#!/bin/sh
# The hardware renderer's clear handling (GS/Renderers/HW/
# GSRendererHWClear.c, and the sprite replace in GSRendererHWVertex.c)
# held to the C++ it replaces (reference.cpp, kept as it was) on random
# draws. The C, and the driver, built as C89; on x86 at SSE2, SSE4.1 and,
# where the CPU has it, AVX2, the reference with it (both without fused
# multiply-adds, so the floats are the same operations), the tiers built
# and run side by side; what they link that is not under test (tables,
# containers, allocators) built once. Sanitized on Linux x86. Runnable
# from ANY directory.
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
X86=""
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; X86=1; LDSTATIC=-static; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
  x86_64*linux*) X86=1; [ -z "$SAN" ] && SAN="-fsanitize=address,undefined -fno-sanitize-recover=all" ;;
  *) case "$(uname -m 2>/dev/null)" in x86_64|i?86) X86=1 ;; esac ;;
esac
TMP=${TMPDIR:-/tmp}/gshwclear.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT
C89W=""
"$CC" --version 2>/dev/null | grep -q clang && C89W=-Wno-c99-extensions
LC="$ROOT/libretro/libretro-common"

BASE=""
[ -n "$X86" ] && BASE="-msse2 -mno-sse3"

# What every tier links that is not under test: built once, side by side
support() {
	CF="-O2 -g -DNDEBUG -DPCSX2_CORE -fno-strict-aliasing -ffp-contract=off $BASE $SAN"
	O="$TMP/support"
	mkdir -p "$O"
	for u in GSDrawQuery GSUtil GSPsm GSTables GSLocalMemoryMaps GSOffset GSPage2Tile Renderers/Common/GSFlatMap \
		Renderers/Common/GSBuddy Renderers/HW/GSSpriteSnap; do
		"$CC" $CF -std=gnu99 -w $INC -c "$ROOT/pcsx2/GS/$u.c" -o "$O/c_$(basename "$u").o" &
	done
	for u in encodings/encoding_xxh3 features/features_cpu memmap/memalign; do
		"$CC" $CF -w -I"$LC/include" -c "$LC/$u.c" -o "$O/c_lc_$(basename "$u").o" &
	done
	wait
	for f in GSDrawQuery GSUtil GSPsm GSTables GSLocalMemoryMaps GSOffset GSPage2Tile GSFlatMap GSBuddy GSSpriteSnap; do
		[ -f "$O/c_$f.o" ] || { echo "support: $f did not build"; exit 1; }
	done
}

tier() {
	T=$1
	ARCH=$2
	CF="-O2 -g -DNDEBUG -DPCSX2_CORE -fno-strict-aliasing -ffp-contract=off $ARCH $SAN"
	O="$TMP/$T"
	mkdir -p "$O"
	"$CC" $CF -std=c89 -pedantic -Wall -Wextra -Wno-long-long -Wno-variadic-macros -Wno-unused-function \
		-Werror=declaration-after-statement $C89W -Dinline=__inline__ $INC \
		-c "$ROOT/pcsx2/GS/Renderers/HW/GSRendererHWClear.c" -o "$O/c_clear.o" 2> "$O/c.log" || { cat "$O/c.log"; exit 1; }
	grep -E "GSRendererHWClear\.c:[0-9]+:[0-9]+: (warning|error)" "$O/c.log" && exit 1
	"$CC" $CF -std=c89 -pedantic -Wall -Wextra -Wno-long-long -Wno-variadic-macros -Wno-unused-function \
		-Werror=declaration-after-statement $C89W -Dinline=__inline__ $INC \
		-c "$ROOT/pcsx2/GS/Renderers/HW/GSRendererHWVertex.c" -o "$O/c_vertex.o" 2> "$O/v.log" || { cat "$O/v.log"; exit 1; }
	grep -E "GSRendererHWVertex\.c:[0-9]+:[0-9]+: (warning|error)" "$O/v.log" && exit 1
	"$CC" $CF -std=gnu99 -w $INC -c "$ROOT/pcsx2/GS/Renderers/HW/GSRendererHWQuery.c" -o "$O/c_query.o"
	"$CXX" $CF -std=c++17 -w $INC -c "$DIR/reference.cpp" -o "$O/ref.o"
	"$CC" $CF -std=c89 -pedantic -Wall -Wextra -Wno-long-long -Wno-variadic-macros -Wno-unused-function \
		-Werror=declaration-after-statement $C89W -Dinline=__inline__ $INC -c "$DIR/driver.c" -o "$O/driver.o" 2> "$O/d.log" || { cat "$O/d.log"; exit 1; }
	grep -E "driver\.c:[0-9]+:[0-9]+: (warning|error)" "$O/d.log" && exit 1
	"$CXX" $SAN $LDSTATIC "$O/driver.o" "$O/ref.o" "$O"/c_*.o "$TMP"/support/c_*.o -o "$O/gshwclear$EXE"
	echo "[$T]"
	$RUN "$O/gshwclear$EXE" ${GSHWCLEAR_N:-}
}

# The tiers side by side, each into its own log; reported in order, and
# the suite fails if any did
TIERS=""
run_tier() {
	mkdir -p "$TMP/$1"
	( tier "$1" "$2" ) > "$TMP/$1.log" 2>&1 &
	TIERS="$TIERS $1:$!"
}

support
if [ -n "$X86" ]; then
	run_tier sse2 "-msse2 -mno-sse3"
	run_tier sse4 -msse4.1
	if [ -n "$RUN" ] || grep -q " avx2 " /proc/cpuinfo 2>/dev/null; then
		run_tier avx2 "-msse4.1 -mavx -mavx2 -mbmi -mbmi2 -mfma"
	fi
else
	run_tier native ""
fi
FAILED=0
for t in $TIERS; do
	wait "${t#*:}" || FAILED=1
	cat "$TMP/${t%%:*}.log"
done
exit $FAILED
