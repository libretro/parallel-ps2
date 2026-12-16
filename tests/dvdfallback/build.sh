#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
SANFLAGS=${SANFLAGS:-}
[ -z "${SANITIZER:-}" ] || SANFLAGS="-fsanitize=$SANITIZER"
"$CC" -std=gnu89 -O1 -g -Wall -Wextra -Werror $SANFLAGS \
    -DHAVE_NATIVE_DVD -D__LIBRETRO__ -I "$ROOT" -I "$ROOT/pcsx2" \
    -I "$ROOT/common" -I "$ROOT/libretro/libretro-common/include" \
    "$DIR/fallback.c" "$ROOT/libretro/libretro-common/compat/compat_strl.c" \
    -o "$TMP/test"
"$TMP/test"
"$CC" -std=c89 -Wall -Wextra -Werror -I "$ROOT/libretro/libretro-common/include" \
    "$DIR/off.c" -o "$TMP/off"
"$TMP/off"
