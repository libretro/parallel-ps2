#!/bin/sh
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
GC="-Wl,--gc-sections"
case "$(uname -s)" in Darwin*) GC="-Wl,-dead_strip" ;; esac
SANFLAGS="${SANFLAGS:-}"
[ -n "${SANITIZER:-}" ] && SANFLAGS="-fsanitize=$SANITIZER -fno-sanitize-recover=all"
${CC:-cc} -std=gnu89 -O1 -g -D__LIBRETRO__ -Werror=declaration-after-statement \
 -ffunction-sections -fdata-sections $GC $SANFLAGS \
 -I"$ROOT" -I"$ROOT/pcsx2" -I"$ROOT/common" -I"$ROOT/common/include" \
 -I"$ROOT/libretro/libretro-common/include" -I"$ROOT/3rdparty/include" \
 "$DIR/main.c" "$ROOT/patch_manager/patch_manager.c" "$ROOT/patch_manager/ttt/early_fps.c" -o "$TMP/test"
"$TMP/test"
