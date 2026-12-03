#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
ulimit -c 0
${CC:-cc} -std=c89 -Wall -Wextra -Werror -I"$DIR" -I"$ROOT/pcsx2" \
	-I"$ROOT/libretro/libretro-common/include" \
	"$ROOT/pcsx2/arm64/Switch2Jit.c" "$DIR/main.c" -o "$TMP/switch2jit"
"$TMP/switch2jit"
