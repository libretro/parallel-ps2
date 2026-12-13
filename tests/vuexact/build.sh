#!/bin/sh
# With VU accurate add/sub and exact multiply on, every VU upper op from
# the recompiler gives the interpreter's result bits, on VU0, VU1 and as
# COP2 macro ops.
#
# Runs the built core: pcsx2_libretro.so/.dll/.dylib at the top of the
# tree, or LRPS2_CORE. Without one the harness is still compiled and the
# run is skipped. No BIOS or content is needed; the harness writes a
# synthetic BIOS image into a scratch system directory.
#
# The harness is not built with SANITIZER: what it checks happens inside
# the core, which is built separately.
#
# A core for another architecture runs through LRPS2_RUN, with CC its
# cross compiler, e.g. the arm64 core under qemu-user:
#   CC=aarch64-linux-gnu-gcc LRPS2_RUN="qemu-aarch64 -L /usr/aarch64-linux-gnu" \
#   VUEXACT_ARGS=micro
# (micro: VU0/VU1 micro mode only; the COP2 third is slow under qemu-user.)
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
	-o "$DIR/vuexact" "$DIR/main.c" $LIBS
echo "built: $DIR/vuexact"

case "$(uname -m)" in
	x86_64|amd64|AMD64|aarch64|arm64) ;;
	*) echo "skip: the x86-64 and arm64 VU recompilers are what this checks"; exit 0 ;;
esac
if [ ! -f "$CORE" ]; then
	echo "skip: no core at $CORE (build it, or set LRPS2_CORE)"
	exit 0
fi

SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT
${LRPS2_RUN:-} "$DIR/vuexact" "$CORE" "$SCRATCH" ${VUEXACT_ARGS:-}
