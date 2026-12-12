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
