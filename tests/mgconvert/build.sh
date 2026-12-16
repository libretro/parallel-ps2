#!/bin/sh
# Standalone CLI; synthetic fixtures only. No core binaries are rebuilt.
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
PYTHON=${PYTHON:-python3}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
SANFLAGS=${SANFLAGS:-}
[ -z "${SANITIZER:-}" ] || SANFLAGS="-fsanitize=$SANITIZER"
LIBS=
case $("$CC" -dumpmachine) in *mingw*) LIBS=-lbcrypt ;; esac
"$CC" -std=c89 -O1 -g -Wall -Wextra -Werror $SANFLAGS -I "$ROOT" \
    "$ROOT/tools/mg-key-convert/main.c" "$ROOT/pcsx2/CDVD/MgDes.c" \
    $LIBS -o "$TMP/mg-key-convert"
# LTO/section GC keep just the production decoder without runtime I/O.
"$CC" -std=gnu89 -O1 -g -Wall -Wextra $SANFLAGS -D__LIBRETRO__ \
    -flto -ffunction-sections -fdata-sections -I "$ROOT" -I "$ROOT/pcsx2" \
    -I "$ROOT/common" -I "$ROOT/libretro/libretro-common/include" \
    "$DIR/decode.c" "$ROOT/pcsx2/CDVD/MechaMg.c" "$ROOT/pcsx2/CDVD/MgDes.c" \
    -Wl,--gc-sections -o "$TMP/decode"
"$PYTHON" "$DIR/test.py" "$TMP/mg-key-convert" "$TMP/decode" "$TMP"
