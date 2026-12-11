#!/bin/sh
# TLB exceptions from EE loads and stores, through the built core on a
# synthetic BIOS image (see main.c): the interpreter's exception log must
# be the expected one, and the x86 recompiler, with fastmem on and off,
# must end in the same state as the interpreter -- the same exceptions,
# every register, the memory written.
#
# Runs the built core: pcsx2_libretro.so/.dll/.dylib at the top of the
# tree, or LRPS2_CORE. Without one the harness is still compiled and the
# run is skipped. The arm64 recompiler does not raise TLB exceptions from
# loads and stores yet; on AArch64 only the interpreter is checked.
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
	-I"$ROOT/libretro/libretro-common/include" -o "$DIR/tlbexc$EXE" "$DIR/main.c" $LIBS

if [ ! -f "$CORE" ]; then
	echo "tlbexc: skipped, no core at $CORE"
	exit 0
fi

SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT
run() {
	mkdir -p "$SCRATCH/$1"
	timeout 300 "$DIR/tlbexc$EXE" "$CORE" "$SCRATCH/$1" $2 $3 > "$SCRATCH/$1.out"
}
fail=0

run interp Interpreter disabled
if ! grep -v "^gpr\|^fpr\|^mem" "$SCRATCH/interp.out" | diff -u "$DIR/expected.txt" - ; then
	echo "tlbexc: the interpreter's exceptions are not the expected ones"
	fail=1
fi

case "$("${CC:-cc}" -dumpmachine 2>/dev/null)" in
	aarch64*) echo "tlbexc: interpreter ok; the arm64 recompiler is not checked"; exit $fail ;;
esac

for fm in disabled enabled; do
	run rec_$fm Recompiler $fm
	if ! diff -u "$SCRATCH/interp.out" "$SCRATCH/rec_$fm.out"; then
		echo "tlbexc: the recompiler (fastmem $fm) differs from the interpreter"
		fail=1
	fi
done

[ $fail = 0 ] && echo "tlbexc: ok (interpreter, recompiler with fastmem off and on)"
exit $fail
