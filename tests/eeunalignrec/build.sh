#!/bin/sh
# The EE's unaligned load and store pairs through the built core on a
# synthetic BIOS (see main.c), at offsets across a page boundary and in
# mid-page, on the interpreter and the recompiler (fastmem on and off,
# and with software code protection where the recompiler is arm64's).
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
	-I"$ROOT" -I"$ROOT/pcsx2" -I"$ROOT/common" -I"$ROOT/libretro/libretro-common/include" \
	-o "$DIR/eeunalignrec$EXE" "$DIR/main.c" $LIBS

if [ ! -f "$CORE" ]; then
	echo "eeunalignrec: skipped, no core at $CORE"
	exit 0
fi

RUN=""
SOFT=""
case "$("${CC:-cc}" -dumpmachine 2>/dev/null)" in
	aarch64*)
		SOFT=1
		if [ "$(uname -m 2>/dev/null)" != aarch64 ]; then
			RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu"
		fi ;;
esac

SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT
fail=0
run() {
	name=$1; shift
	mkdir -p "$SCRATCH/$name"
	timeout 900 $RUN "$DIR/eeunalignrec$EXE" "$CORE" "$SCRATCH/$name" "$@" > "$SCRATCH/$name.out"
	if ! grep -q "^done 600df00d" "$SCRATCH/$name.out"; then
		echo "eeunalignrec: $name did not finish"; cat "$SCRATCH/$name.out"; fail=1; return
	fi
	if ! grep -q "^wrong 0$" "$SCRATCH/$name.out"; then
		echo "eeunalignrec: $name gave the wrong results"; cat "$SCRATCH/$name.out"; fail=1; return
	fi
	echo "eeunalignrec: $name ok ($(sed -n 's/^checked //p' "$SCRATCH/$name.out") results)"
}

run interp Interpreter disabled
run rec_fastmem_disabled Recompiler disabled
run rec_fastmem_enabled Recompiler enabled
[ -n "$SOFT" ] && run rec_soft Recompiler disabled soft

exit $fail
