#!/bin/sh
# Supply a profiler core with LRPS2_TEST_PGS_VRAM_BYTES=8388608 in the
# GSRendererPGS.cpp compile to exercise the opt-in backend before UI wiring.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/pgs8.XXXXXX")
trap 'rm -rf "$TMP"' EXIT
LIBS="-ldl -rdynamic"; EXE=""
case "$(uname -s)" in
 MINGW*|MSYS*|CYGWIN*) LIBS=""; EXE=.exe ;;
 Darwin) LIBS="" ;;
esac
"$CC" -O2 -std=c89 -I "$ROOT/libretro/libretro-common/include" \
 "$ROOT/tests/swdraw/main.c" $LIBS -o "$TMP/bios$EXE"
"$CC" -O2 -std=c99 -I "$ROOT/libretro/libretro-common/include" \
 -I "$ROOT/3rdparty/vulkan-headers/include" "$ROOT/tests/vknegotiate/main.c" $LIBS -o "$TMP/frontend$EXE"
if [ -z "${LRPS2_TEST_PGS8_CORE:-}" ]; then
 echo "pgs8: skip runtime: supply LRPS2_TEST_PGS8_CORE (profiler eight-MiB core)"
 exit 0
fi
set -- "$TMP/bios$EXE" "$TMP/frontend$EXE" "$LRPS2_TEST_PGS8_CORE" "$TMP/runs"
[ -z "${LRPS2_CORE:-}" ] || set -- "$@" --core4 "$LRPS2_CORE"
[ -z "${PGS8_REPORT:-}" ] || set -- "$@" --report "$PGS8_REPORT"
[ "${PGS8_HIGH_RES_ONLY:-0}" != 1 ] || set -- "$@" --high-res-only
python3 "$DIR/check.py" "$@"
