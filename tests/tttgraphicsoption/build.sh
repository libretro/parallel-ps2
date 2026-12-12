#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
out=${TMPDIR:-/tmp}/tttgraphicsoption-$$
trap 'rm -f "$out"' EXIT HUP INT TERM
${CC:-cc} -std=gnu89 -O2 -Wall -Wextra -Werror=declaration-after-statement ${CFLAGS:-} -ffunction-sections -fdata-sections -I"$root" -I"$root/libretro/libretro-common/include" "$root/tests/tttgraphicsoption/main.c" "$root/patch_manager/patch_manager.c" -Wl,--gc-sections ${LDFLAGS:-} "$root/patch_manager/ttt/early_fps.c" -o "$out"
"$out"
