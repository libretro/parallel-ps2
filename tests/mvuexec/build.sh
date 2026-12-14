#!/bin/sh
# VU1 micro programs run through the x86 microVU. See main.c.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
SANFLAGS="${SANFLAGS:-}"
[ -n "$SANITIZER" ] && SANFLAGS="-fsanitize=$SANITIZER"
# With a ps2autotests checkout, the EFU results are also scored against
# the console captures (reported, not held)
if [ -n "${PS2AUTOTESTS:-}" ] && [ -f "$PS2AUTOTESTS/tests/vu/lower/efu.expected" ]; then
	MVUEXEC_EFU_EXPECTED="$PS2AUTOTESTS/tests/vu/lower/efu.expected"
	export MVUEXEC_EFU_EXPECTED
fi

# arm64 microVU: diff.c through a64.c, native on an ARM host, otherwise
# with the cross compiler under qemu-user when both are there.
a64() {
	A64CC=""
	A64RUN=""
	case "$("$CC" -dumpmachine 2>/dev/null)" in
	  aarch64*) A64CC="$CC"; [ "$(uname -m)" = aarch64 ] || A64RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
	  *mingw*) ;;
	  *) if command -v aarch64-linux-gnu-gcc >/dev/null 2>&1 && command -v qemu-aarch64 >/dev/null 2>&1; then
	       A64CC=aarch64-linux-gnu-gcc; A64RUN="qemu-aarch64 -L /usr/aarch64-linux-gnu"
	     fi ;;
	esac
	echo "== VU1 ops through arm64 microVU against the interpreter =="
	if [ -z "$A64CC" ]; then
		echo "  skipped: no AArch64 compiler and qemu-aarch64"
		return 0
	fi
	A64OBJ="$DIR/.obja64"
	rm -rf "$A64OBJ" && mkdir -p "$A64OBJ"
	A64INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include -I$ROOT/libretro/libretro-common/include -I$ROOT/3rdparty -I$ROOT/3rdparty/include"
	A64FLAGS="-std=gnu89 -O1 -g -D_GNU_SOURCE -D__LIBRETRO__ -DPCSX2_CORE"
	for src in arm64/aVU arm64/a64emit arm64/AsmHelpers VUops VU1microInterp VU0microInterp EmuOptions; do
		"$A64CC" $A64FLAGS -w $A64INC -c "$ROOT/pcsx2/$src.c" -o "$A64OBJ/$(basename $src).o"
	done
	"$A64CC" $A64FLAGS -w -frounding-math $A64INC -c "$ROOT/pcsx2/ps2float.c" -o "$A64OBJ/ps2float.o"
	"$A64CC" $A64FLAGS -w $A64INC -c "$ROOT/libretro/libretro-common/memmap/memalign.c" -o "$A64OBJ/memalign.o"
	"$A64CC" $A64FLAGS -Wall -Wno-unused-function $A64INC -c "$DIR/diff.c" -o "$A64OBJ/diff.o"
	"$A64CC" $A64FLAGS -Wall -Wno-unused-function $A64INC -c "$DIR/a64.c" -o "$A64OBJ/a64.o"
	"$A64CC" -o "$DIR/mvuexec_a64" "$A64OBJ"/*.o -lm
	rm -rf "$A64OBJ"
	$A64RUN "$DIR/mvuexec_a64" || { rm -f "$DIR/mvuexec_a64"; return 1; }
	rm -f "$DIR/mvuexec_a64"
}

echo "== VU1 micro programs through x86 microVU, run =="
case "$("$CC" -dumpmachine 2>/dev/null)" in
  x86_64*|amd64*) ;;
  *) echo "  skipped: the emitted code is x86-64"; a64; exit $? ;;
esac
EXE=""
RUN=""
# Non-PIE: the recompiler addresses VU state abs32 or rip-relative, as it
# can where the core maps its code arena near the image.
PIE="-fno-pie"
LPIE="-no-pie"
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; PIE=""; LPIE="-static"; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
esac
# The arm64 half shares nothing with this one but the sources: it runs
# alongside, its log held and printed after this half's.
A64PID=""
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) ;;
  *) a64 > "$DIR/.a64.log" 2>&1 & A64PID=$! ;;
esac
trap '[ -n "$A64PID" ] && kill "$A64PID" 2>/dev/null; rm -f "$DIR/.a64.log"' EXIT
INC="-I $ROOT -I $ROOT/pcsx2 -I $ROOT/common -I $ROOT/common/include -I $ROOT/3rdparty/include -I $ROOT/libretro/libretro-common/include"
OBJ="$DIR/.obj"
rm -rf "$OBJ" && mkdir -p "$OBJ"
FLAGS="-std=gnu89 -O1 -g -msse4.1 -D__LIBRETRO__ $PIE $SANFLAGS"
for c in x86/microVU VUops x86/iCore VU1microInterp VU0microInterp EmuOptions; do
	"$CC" $FLAGS -w $INC -c "$ROOT/pcsx2/$c.c" -o "$OBJ/$(basename $c).o"
done
"$CC" $FLAGS -w -frounding-math $INC -c "$ROOT/pcsx2/ps2float.c" -o "$OBJ/ps2float.o"
"$CC" $FLAGS -Wall -Wno-unused-function $INC -c "$DIR/main.c" -o "$OBJ/main.o"
"$CC" $FLAGS -Wall -Wno-unused-function $INC -c "$DIR/diff.c" -o "$OBJ/diff.o"
"$CC" $FLAGS -Wall -c "$DIR/stubs.c" -o "$OBJ/stubs.o"
"$CC" $FLAGS -w $INC -c "$ROOT/libretro/libretro-common/memmap/memalign.c" -o "$OBJ/memalign.o"
"$CC" $SANFLAGS $LPIE -o "$DIR/mvuexec_test$EXE" "$OBJ"/*.o -lm
rm -rf "$OBJ"
# Once per instruction set level microVU emits for: the SSE2 fallbacks,
# the SSE4.1 paths, AVX2 and AVX-512 each held to the interpreter (a
# level the host lacks reports itself skipped)
X86RC=0
for isa in ${MVUEXEC_ISAS:-sse4 sse2 avx2 avx512}; do
	MVUEXEC_ISA=$isa $RUN "$DIR/mvuexec_test$EXE" || X86RC=1
done
rm -f "$DIR/mvuexec_test$EXE"
A64RC=0
if [ -n "$A64PID" ]; then
	wait "$A64PID" || A64RC=1
	A64PID=""
	cat "$DIR/.a64.log"
fi
[ "$X86RC" = 0 ] && [ "$A64RC" = 0 ]
