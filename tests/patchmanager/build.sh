#!/bin/sh
# The Patch Manager's tables (patch_manager/patch_manager.c): the option's
# values, the lookup of a disc by serial and executable CRC, and the
# shape of every list of writes - aligned, unique, the patch's own code
# one run from the start of its low memory, and every jump a patched
# place makes landing in that code. Plain, then ASan+UBSan where the host
# runs them; with a mingw-w64 CC it builds the Windows program and runs
# it under wine.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
SANFLAGS="${SANFLAGS:-}"
EXE=""
RUN=""
LDSTATIC=""
case "$(uname -s 2>/dev/null)" in
  MINGW*|MSYS*|CYGWIN*) EXE=.exe ;;
esac
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*)
    EXE=.exe
    LDSTATIC=-static
    [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}"
    ;;
  aarch64*)
    [ "$(uname -m 2>/dev/null)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu"
    ;;
esac
TMP=${TMPDIR:-/tmp}/patchmanager.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

build() { # output, extra flags
	"$CC" -std=c89 -pedantic -Wall -Wextra -Werror -Wno-long-long \
		$2 -I "$ROOT/libretro" -I "$ROOT/libretro/libretro-common/include" -I "$ROOT/patch_manager" $LDSTATIC -o "$TMP/$1$EXE" \
		"$DIR/main.c" "$DIR/floor.c" "$DIR/display.c" "$DIR/options.c" "$DIR/pal_fps.c" "$ROOT/patch_manager/patch_manager.c" "$ROOT/patch_manager/ttt/early_fps.c"
}

build patchmanager "-O2 -g $SANFLAGS"
$RUN "$TMP/patchmanager$EXE"
if [ -z "$SANFLAGS" ] && [ -z "$RUN" ] && [ -z "$EXE" ]; then
	build patchmanager_asan "-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"
	"$TMP/patchmanager_asan"
fi
