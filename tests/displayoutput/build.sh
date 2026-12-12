#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
RUN=""
EXE=""
LDSTATIC=""
case "$("$CC" -dumpmachine)" in
 *mingw*) RUN="${WINE:-wine}"; LDSTATIC=-static; EXE=.exe ;;
esac
build() {
 "$CC" $LDSTATIC -std=c89 -pedantic -Wall -Wextra -Werror -Wno-long-long "$@" \
  "$DIR/main.c" "$ROOT/patch_manager/patch_manager.c" "$ROOT/patch_manager/ttt/early_fps.c" -lm -o "$TMP/test$EXE"
 $RUN "$TMP/test$EXE"
}
build -O2
if [ -z "$RUN" ]; then
 build -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all
fi

# Compile the two real accessor bodies, without unrelated config/platform
# entry points that COFF's linker retains even with --gc-sections.
{
 printf '#include "Config.h"\nPcsx2Config EmuConfig;\n'
 awk '/^u32 emu_config_cable_framerate_mhz/{emit=1} /^u64 emu_fpcr_set_fpu/{emit=0} emit {print}' "$ROOT/pcsx2/Pcsx2Config.c"
} > "$TMP/clock_config.c"
"$CC" $LDSTATIC -std=gnu89 -O2 \
 -I "$ROOT" -I "$ROOT/pcsx2" -I "$ROOT/common" -I "$ROOT/common/include" \
 -I "$ROOT/3rdparty/include" -I "$ROOT/libretro/libretro-common/include" \
 "$DIR/clock.c" "$TMP/clock_config.c" -lm -o "$TMP/clock$EXE"
$RUN "$TMP/clock$EXE"
