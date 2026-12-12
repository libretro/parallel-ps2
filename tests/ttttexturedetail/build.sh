#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
out=${TMPDIR:-/tmp}/ttttexturedetail-$$
trap 'rm -f "$out"' EXIT HUP INT TERM
${CC:-cc} -std=gnu89 -O2 -Wall -Wextra -Werror=declaration-after-statement ${CFLAGS:-} -I"$root" "$root/tests/ttttexturedetail/main.c" ${LDFLAGS:-} -o "$out"
"$out"
