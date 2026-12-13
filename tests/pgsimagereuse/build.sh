#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
CC=${CC:-cc}
"$CC" -std=c89 -pedantic-errors -Wall -Wextra -O2 -I "$ROOT/pcsx2/GS/parallel-gs/gs" "$DIR/main.c" -o "$TMP/test"
"$TMP/test"
if [ "$(uname -s)" = Linux ]; then
 "$CC" -std=c89 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -I "$ROOT/pcsx2/GS/parallel-gs/gs" "$DIR/main.c" -o "$TMP/sanitize"
 "$TMP/sanitize"
fi
