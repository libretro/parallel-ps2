#!/bin/sh
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
FLAGS="${SANFLAGS:-}"
[ -n "${SANITIZER:-}" ] && FLAGS="-fsanitize=$SANITIZER -fno-sanitize-recover=all"
${CC:-cc} -std=gnu89 -O1 -g -D__LIBRETRO__ -Werror=declaration-after-statement \
 $FLAGS -I"$ROOT" -I"$ROOT/libretro" -I"$ROOT/libretro/libretro-common/include" \
 "$DIR/main.c" "$ROOT/patch_manager/patch_manager.c" "$ROOT/patch_manager/ttt/early_fps.c" -o "$TMP/test"
"$TMP/test"

${CC:-cc} -std=c99 -O1 -Wall -Wextra -Werror $FLAGS "$DIR/theater.c" -o "$TMP/theater"
"$TMP/theater"

${CC:-cc} -std=c99 -O1 -Wall -Wextra -Werror $FLAGS "$DIR/drive.c" -o "$TMP/drive"
"$TMP/drive"
