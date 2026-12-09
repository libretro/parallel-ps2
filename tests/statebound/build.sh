#!/bin/sh
# retro_serialize writes nothing past the size it is given, whether the
# state fits or not. See main.c.
#
# Runs the built core: pcsx2_libretro.so/.dll/.dylib at the top of the
# tree, or LRPS2_CORE. Without one the harness is still compiled and the
# run is skipped. No BIOS or content is needed; the harness writes a
# synthetic BIOS image into a scratch system directory.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)

case "$(uname -s)" in
	MINGW*|MSYS*|CYGWIN*) CORE="$ROOT/pcsx2_libretro.dll";   LIBS="" ;;
	Darwin)               CORE="$ROOT/pcsx2_libretro.dylib"; LIBS="" ;;
	*)                    CORE="$ROOT/pcsx2_libretro.so";    LIBS="-ldl" ;;
esac
CORE=${LRPS2_CORE:-$CORE}

${CC:-cc} -std=c89 -pedantic -Wall -Wno-long-long -O2 ${CFLAGS} \
	-I "$ROOT/libretro/libretro-common/include" \
	-o "$DIR/statebound" "$DIR/main.c" $LIBS
echo "built: $DIR/statebound"

if [ ! -f "$CORE" ]; then
	echo "skip: no core at $CORE (build it, or set LRPS2_CORE)"
	exit 0
fi

SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT
if ! timeout 300 "$DIR/statebound" "$CORE" "$SCRATCH"; then
	echo "  FAIL: a state written past the size it was given"
	exit 1
fi

# Exercise the larger memory payload and the memory-layout guard too.
timeout 300 "$DIR/statebound" "$CORE" "$SCRATCH" tool
