#!/bin/sh
# The hardware renderer's CPU draws (GS/Renderers/HW/GSRendererHWCPU.c and
# GSRendererHWMultiISA.c) held to the C++ they replace (reference.cpp,
# kept as it was) on random draws: what SwPrimRender hands the rasterizer
# and every call it makes, the small sprite test, and what SwSpriteRender
# writes to local memory. The C built as C89; on x86 once at the SSE4.1
# tier and once at AVX2 when the CPU has it. Sanitized on Linux x86, and
# for mingw-w64 and AArch64 when CC and CXX are those. Runnable from ANY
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
X86=""
LDSTATIC=""
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; X86=1; LDSTATIC=-static; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
  x86_64*linux*) X86=1; [ -z "$SAN" ] && SAN="-fsanitize=address,undefined -fno-sanitize-recover=all" ;;
  *) case "$(uname -m 2>/dev/null)" in x86_64|i?86) X86=1 ;; esac ;;
esac
TMP=${TMPDIR:-/tmp}/gshwcpu.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

C89W=""
"$CC" --version 2>/dev/null | grep -q clang && C89W=-Wno-c99-extensions
LC="$ROOT/libretro/libretro-common"

# One tier: its flags, and a name for its objects
tier() {
	T=$1
	ARCH=$2
	CF="-O1 -g -DNDEBUG -DPCSX2_CORE -fno-strict-aliasing $ARCH $SAN"
	O="$TMP/$T"
	mkdir -p "$O"
	for f in GSRendererHWCPU GSRendererHWMultiISA; do
		"$CC" $CF -std=c89 -pedantic -Wall -Wextra -Wno-long-long -Wno-variadic-macros -Wno-unused-function \
			-Werror=declaration-after-statement $C89W -Dinline=__inline__ $INC \
			-c "${GSHWCPU_DIR:-$ROOT/pcsx2/GS/Renderers/HW}/$f.c" -o "$O/c_$f.o" 2> "$O/c.log" || { cat "$O/c.log"; exit 1; }
		grep -E "$f\.c:[0-9]+:[0-9]+: (warning|error)" "$O/c.log" && exit 1
	done
	for u in GS/GSPsm GS/GSTables GS/GSUtil GS/GSLocalMemoryMaps GS/GSPage2Tile GS/GSOffset \
		GS/Renderers/Common/GSFlatMap GS/Renderers/Common/GSBuddy GS/GSWrappedMemory; do
		"$CC" $CF -std=gnu99 -w $INC -c "$ROOT/pcsx2/$u.c" -o "$O/c_$(basename "$u").o"
	done
	for u in memmap/memalign encodings/encoding_xxh3 features/features_cpu compat/compat_strl time/rtime; do
		"$CC" $CF -w -I"$LC/include" -c "$LC/$u.c" -o "$O/c_lc_$(basename "$u").o"
	done
	# (the old code read fields it never set: zero, as the C has them)
	"$CXX" $CF -std=c++17 -w -ftrivial-auto-var-init=zero $INC -c "$DIR/reference.cpp" -o "$O/ref.o"
	"$CXX" $CF -std=c++17 -Wall -Wno-class-memaccess -Wno-invalid-offsetof $INC -c "$DIR/driver.cpp" -o "$O/driver.o"
	"$CXX" $SAN $LDSTATIC "$O/driver.o" "$O/ref.o" "$O"/c_*.o -o "$O/gshwcpu$EXE"
	echo "[$T]"
	$RUN "$O/gshwcpu$EXE" ${GSHWCPU_N:-}
}

if [ -n "$X86" ]; then
	tier sse4 -msse4.1
	if [ -n "$RUN" ] || grep -q " avx2 " /proc/cpuinfo 2>/dev/null; then
		tier avx2 "-msse4.1 -mavx -mavx2 -mbmi -mbmi2 -mfma"
	fi
else
	tier native ""
fi
