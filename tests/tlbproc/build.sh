#!/bin/sh
# Code run at one kuseg address the TLB maps to other pages over time,
# through the built core on a synthetic BIOS image (see main.c): the
# interpreter must give the expected value from every call, and the
# recompiler, with fastmem on and off, the same.
#
# Runs the built core: pcsx2_libretro.so/.dll/.dylib at the top of the
# tree, or LRPS2_CORE. Without one the harness is still compiled and the
# run is skipped. An AArch64 harness (CC an AArch64 compiler) runs an
# AArch64 core, under qemu off AArch64 hardware.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)

case "$(uname -s)" in
	MINGW*|MSYS*|CYGWIN*) CORE="$ROOT/pcsx2_libretro.dll";   LIBS=""; EXE=.exe ;;
	Darwin)               CORE="$ROOT/pcsx2_libretro.dylib"; LIBS=""; EXE= ;;
	*)                    CORE="$ROOT/pcsx2_libretro.so";    LIBS="-ldl"; EXE= ;;
esac
CORE=${LRPS2_CORE:-$CORE}

"${CC:-cc}" -std=gnu89 -O1 -g -Wall -Werror=declaration-after-statement \
	-I"$ROOT/libretro/libretro-common/include" -o "$DIR/tlbproc$EXE" "$DIR/main.c" $LIBS

if [ ! -f "$CORE" ]; then
	echo "tlbproc: skipped, no core at $CORE"
	exit 0
fi

RUN=""
case "$("${CC:-cc}" -dumpmachine 2>/dev/null)" in
	aarch64*)
		if [ "$(uname -m 2>/dev/null)" != aarch64 ]; then
			RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu"
		fi ;;
esac

SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT
run() {
	mkdir -p "$SCRATCH/$1"
	timeout 600 $RUN "$DIR/tlbproc$EXE" "$CORE" "$SCRATCH/$1" $2 $3 > "$SCRATCH/$1.out" || true
}
fail=0

run interp Interpreter disabled
if ! diff -u "$DIR/expected.txt" "$SCRATCH/interp.out"; then
	echo "tlbproc: the interpreter's calls are not the expected ones"
	fail=1
fi

for fm in disabled enabled; do
	run rec_$fm Recompiler $fm
	if ! diff -u "$SCRATCH/interp.out" "$SCRATCH/rec_$fm.out"; then
		echo "tlbproc: the recompiler (fastmem $fm) differs from the interpreter"
		fail=1
	fi
done

[ $fail = 0 ] && echo "tlbproc: ok (interpreter, recompiler with fastmem off and on)"
exit $fail
