#!/bin/sh
# Code the EE rewrites, through the built core on a synthetic BIOS (see
# main.c): stores of every width, through kseg0, kseg1 and the TLB, and an
# SPR DMA. The interpreter and the recompiler -- with the host's page
# protection (fastmem on and off) and with the vtlb's software protection,
# the Switch 2's -- must each come to the sums the model says.
#
# Runs the built core: pcsx2_libretro.so/.dll/.dylib at the top of the
# tree, or LRPS2_CORE. Without one the harness is still compiled and the
# run is skipped. An AArch64 harness (CC an AArch64 compiler) runs an
# AArch64 core, under qemu off AArch64 hardware; software protection is
# the arm64 recompiler's, so only that run has it.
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
	-I"$ROOT/libretro/libretro-common/include" -o "$DIR/smcprot$EXE" "$DIR/main.c" $LIBS

if [ ! -f "$CORE" ]; then
	echo "smcprot: skipped, no core at $CORE"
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
	timeout 600 $RUN "$DIR/smcprot$EXE" "$CORE" "$SCRATCH/$name" "$@" > "$SCRATCH/$name.out"
	if ! grep -q "^done 600df00d" "$SCRATCH/$name.out"; then
		echo "smcprot: $name did not finish"; cat "$SCRATCH/$name.out"; fail=1; return
	fi
	sums=$(sed -n 's/^sums //p' "$SCRATCH/$name.out")
	model=$(sed -n 's/^model //p' "$SCRATCH/$name.out")
	if [ "$sums" != "$model" ]; then
		echo "smcprot: $name came to $sums, not $model: it ran code that had been rewritten"; fail=1
	else
		echo "smcprot: $name ok ($sums)"
	fi
}

run interp Interpreter disabled
run rec_fastmem_disabled Recompiler disabled
run rec_fastmem_enabled Recompiler enabled
[ -n "$SOFT" ] && run rec_soft Recompiler disabled soft

exit $fail
