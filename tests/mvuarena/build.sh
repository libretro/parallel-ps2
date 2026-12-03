#!/bin/sh
# The microVU arena and the lists in it (see main.c).
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
SANFLAGS="${SANFLAGS:-}"
[ -n "$SANITIZER" ] && SANFLAGS="-fsanitize=$SANITIZER"
LC="$ROOT/libretro/libretro-common"
OUT="$DIR/mvuarena${EXE:-}"
"$CC" -std=c89 -O1 -g -Wall -Werror=declaration-after-statement -Wno-long-long $SANFLAGS \
	-I"$ROOT" -I"$ROOT/pcsx2" -I"$ROOT/common" -I"$ROOT/common/include" -I"$LC/include" \
	-o "$OUT" "$DIR/main.c" "$LC/memmap/memalign.c"
[ -n "${NO_RUN:-}" ] || "$OUT"
