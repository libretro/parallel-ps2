#!/bin/sh
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
CC=${CC:-cc}
RUN=""
ARCH="-msse4.1"
STATIC=""
case "$("$CC" -dumpmachine)" in
 *mingw*) STATIC=-static; [ "$(uname -s)" != Linux ] || RUN="${WINE:-wine}" ;;
 aarch64*) ARCH=""; [ "$(uname -m)" = aarch64 ] || RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
esac
FLAGS="${SANFLAGS:-}"
[ -z "${SANITIZER:-}" ] || FLAGS="-fsanitize=$SANITIZER -fno-sanitize-recover=all"
# Compile the production dispatcher verbatim. COFF unwind/refptr sections
# otherwise retain unrelated syscall bodies, requiring the whole VM to link.
cat > "$TMP/intbreak.c" <<'EOF'
#include "Common.h"
#include "R5900.h"
#include "Memory.h"
#include "patch_manager/ttt/native_pose.h"
#include "patch_manager/ttt/cache_loader.h"
#include "patch_manager/ridge_racer_v/fast_io_hook.h"
int (*lrps2_rr5_read_hook)(void);
void (*lrps2_ttt_cache_loader_hook)(uint32_t,uint32_t,uint32_t,uint32_t,unsigned char*,size_t);
#include "patch_manager/ttt/pose/generated.h"
#include "patch_manager/ttt/pose/generated_usa1.h"
#include "patch_manager/ttt/pose/generated_pal.h"
#include "patch_manager/ttt/pose/generated_jp3.h"
#include "patch_manager/ttt/pose/generated_korea.h"
uint32_t (*lrps2_ttt_pose_break_hook)(uint32_t,uint32_t,unsigned char*,size_t);
EOF
awk '/^void intBREAK\(void\)/ { printing=1 } printing { print } printing && /^}/ { exit }' \
 "$ROOT/pcsx2/R5900OpcodeImpl.c" >> "$TMP/intbreak.c"
"$CC" -std=gnu89 -O1 -g -ffunction-sections -fdata-sections -Werror=declaration-after-statement $ARCH $FLAGS \
 -I"$ROOT" -I"$ROOT/pcsx2" -I"$ROOT/pcsx2/x86" -I"$ROOT/common" -I"$ROOT/common/include" \
 -I"$ROOT/libretro/libretro-common/include" -I"$ROOT/3rdparty" -I"$ROOT/3rdparty/include" \
 "$DIR/main.c" "$TMP/intbreak.c" -Wl,--gc-sections $STATIC -lm -o "$TMP/test.exe"
$RUN "$TMP/test.exe"
