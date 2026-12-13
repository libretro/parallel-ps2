#!/bin/sh
# Output and redundant-work regression; no wall-clock threshold.
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
CC=${CC:-cc}
LIBS="-ldl -rdynamic";PROBE_LIBS="-ldl";EXE=""
case "$(uname -s)" in
 MINGW*|MSYS*|CYGWIN*) LIBS="";PROBE_LIBS="";EXE=.exe;DEFAULT="$ROOT/pcsx2_libretro.dll" ;;
 Darwin) LIBS="";PROBE_LIBS="";DEFAULT="$ROOT/pcsx2_libretro.dylib" ;;
 *) DEFAULT="$ROOT/pcsx2_libretro.so" ;;
esac
"$CC" -O2 -std=c89 -Wall -Wextra -I "$ROOT/libretro/libretro-common/include" "$DIR/main.c" $LIBS -o "$TMP/fixture$EXE"
CORE=${LRPS2_CORE:-$DEFAULT}
if [ ! -f "$CORE" ];then echo "pgspalettewindow: fixture built; runtime skipped (set LRPS2_CORE)";exit 0;fi
"$CC" -O2 -std=c99 -I "$ROOT/libretro/libretro-common/include" -I "$ROOT/3rdparty/vulkan-headers/include" "$ROOT/tests/vknegotiate/main.c" $LIBS -o "$TMP/frontend$EXE"
# The probe is C89; the vendor Vulkan headers use C99 comments.
"$CC" -O2 -std=gnu89 -Werror=declaration-after-statement -isystem "$ROOT/3rdparty/vulkan-headers/include" "$DIR/features.c" $PROBE_LIBS -o "$TMP/features$EXE"
for mode in normal history;do
 if [ "$mode" = history ];then set -- --history;else set --;fi
 SWDRAW_NTSC=1 "$TMP/fixture$EXE" "$@" "$TMP/bios.bin"
 want=$("$TMP/fixture$EXE" "$@" --expect)
unset VN_CONTENT VN_LOAD_STATE VN_LOAD_AFTER VN_SAVE_STATE VN_DUMP_STATE VN_RUNAHEAD VN_LOADS
VN_HASH_RGB=1 VN_HASH_IMAGE=1 VN_COUNT_CALLS=1 VN_FRAMES=40 VN_IDLE_BIOS=1  LRPS2_BIOS="$TMP/bios.bin" VN_RENDERER=paraLLEl-GS  VN_OPTIONS='pcsx2_patch_rr5_display=OFF;pcsx2_patch_ttt_display_enhancements=OFF;pcsx2_system_memory=32MB + 2MB IOP (Retail);pcsx2_mtvu=disabled;pcsx2_pgs_disable_mipmaps=disabled;pcsx2_pgs_ssaa=Native;pcsx2_pgs_high_res_scanout=disabled'  "$TMP/frontend$EXE" "$CORE" "$TMP" v2 > "$TMP/run.log" 2>&1 || { cat "$TMP/run.log";exit 1; }
got=$(sed -n 's/.*image: \([0-9x]*\), hash \([0-9a-f]*\).*/\1:\2/p' "$TMP/run.log")
if [ "$got" != "$want" ];then echo "pgspalettewindow: picture $got, expected $want";exit 1;fi
# Global capacity misses must not decode 48 palettes twice on the
# descriptor-indexing path. Leave room for scanout's startup images.
if [ "$mode" = normal ] && "$TMP/features$EXE";then
 images=$(awk '/run [0-9]+: calls/ {for(i=1;i<=NF;i++)if($i~/^mkimage=/){split($i,a,"=");n+=a[2]}}END{print n+0}' "$TMP/run.log")
 if [ "$images" -gt 72 ];then echo "pgspalettewindow: $images image creations; duplicate palette decoding returned";exit 1;fi
 echo "pgspalettewindow: expected picture, $images image creations (budget 72): ok"
else
 status=$?; if [ "$mode" = normal ];then [ "$status" = 77 ] || exit "$status";fi
 echo "pgspalettewindow: expected picture; work budget inapplicable to this path/history case"
fi
done
