#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
out=${TMPDIR:-/tmp}/rr5graphicsoptions-$$
trap 'rm -f "$out" "$out-metadata"' EXIT HUP INT TERM
${CC:-cc} -std=c89 -pedantic -O2 -Wall -Wextra -Werror -Wno-long-long ${SANFLAGS:-} -ffunction-sections -fdata-sections -I"$root/libretro/libretro-common/include" "$root/tests/rr5graphicsoptions/main.c" "$root/patch_manager/patch_manager.c" "$root/patch_manager/ttt/early_fps.c" -Wl,--gc-sections -o "$out"
"$out"
${CC:-cc} -std=gnu89 -O2 -Wall -Wextra -Werror=declaration-after-statement ${SANFLAGS:-} -I"$root" -I"$root/libretro/libretro-common/include" "$root/tests/rr5graphicsoptions/metadata.c" -o "$out-metadata"
"$out-metadata"
