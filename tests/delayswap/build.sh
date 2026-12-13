#!/bin/sh
# The x86 recompilers' delay-slot swap rules (pcsx2/x86/iDelaySwap.h).
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
SANFLAGS="${SANFLAGS:-}"
[ -n "$SANITIZER" ] && SANFLAGS="-fsanitize=$SANITIZER"
EXE=""
RUN=""
case "$(uname -s 2>/dev/null)" in
  MINGW*|MSYS*|CYGWIN*) EXE=.exe ;;
esac
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; SANFLAGS="$SANFLAGS -static"; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
esac
INC="-I $ROOT -I $ROOT/pcsx2 -I $ROOT/common -I $ROOT/3rdparty/include -I $ROOT/libretro/libretro-common/include"
"$CC" -std=gnu89 -O1 -g -Wall -Wno-unused-function -Werror=declaration-after-statement $SANFLAGS \
	-D__LIBRETRO__ $INC -o "$DIR/delayswap_test$EXE" "$DIR/main.c"
$RUN "$DIR/delayswap_test$EXE"
rm -f "$DIR/delayswap_test$EXE"
