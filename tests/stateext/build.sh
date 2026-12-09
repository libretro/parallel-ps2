#!/bin/sh
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
FLAGS="${SANFLAGS:-}"
[ -n "${SANITIZER:-}" ] && FLAGS="-fsanitize=$SANITIZER -fno-sanitize-recover=all"
${CC:-cc} -std=gnu89 -Wall -Wextra -Werror=declaration-after-statement \
 $FLAGS -O1 -g -I"$ROOT" -I"$ROOT/pcsx2" -I"$ROOT/common/include" \
 -I"$ROOT/libretro/libretro-common/include" "$DIR/main.c" "$ROOT/libretro/state_ext.c" -o "$TMP/test"
"$TMP/test"
