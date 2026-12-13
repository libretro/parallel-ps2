#!/bin/sh
# MADD.S, MSUB.S, MADDA.S and MSUBA.S compiled by the shipping EE
# recompiler in every FPU clamp mode leave every FPU register they do not
# write as it was, with a guest register parked in xmm0 beside them. The
# extra clamp mode once clamped xmm0 in place of ACC when ACC was not
# cached, so whatever guest register sat there came out as fMax.
#
# Runs the built core: pcsx2_libretro.so/.dll/.dylib at the top of the
# tree, or LRPS2_CORE. Without one the harness is still compiled and the
# run is skipped. No BIOS or content is needed; the harness writes a
# synthetic BIOS image into a scratch system directory.
#
# The harness is not built with SANITIZER: what it checks happens inside
# the core, which is built separately.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)

case "$(uname -s)" in
	MINGW*|MSYS*|CYGWIN*) CORE="$ROOT/pcsx2_libretro.dll";   LIBS="" ;;
	Darwin)               CORE="$ROOT/pcsx2_libretro.dylib"; LIBS="" ;;
	*)                    CORE="$ROOT/pcsx2_libretro.so";    LIBS="-ldl" ;;
esac
CORE=${LRPS2_CORE:-$CORE}

${CC:-cc} -std=c89 -pedantic -Wall -Wno-long-long -O2 \
	-I "$ROOT/libretro/libretro-common/include" \
	-o "$DIR/eefpuclamp" "$DIR/main.c" $LIBS
echo "built: $DIR/eefpuclamp"

case "$(uname -m)" in
	x86_64|amd64|AMD64) ;;
	*) echo "skip: the x86-64 recompiler is what this checks"; exit 0 ;;
esac
if [ ! -f "$CORE" ]; then
	echo "skip: no core at $CORE (build it, or set LRPS2_CORE)"
	exit 0
fi

SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT
"$DIR/eefpuclamp" "$CORE" "$SCRATCH"
