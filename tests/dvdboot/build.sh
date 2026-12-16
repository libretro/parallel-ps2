#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
CC=${CC:-cc}
FLAGS=${SANFLAGS:-}
[ -z "${SANITIZER:-}" ] || FLAGS="$FLAGS -fsanitize=$SANITIZER"
EXE=
case "$("$CC" -dumpmachine)" in *mingw*) EXE=.exe ;; esac
python3 "$DIR/generate.py" "$TMP/test.c"
"$CC" -std=c89 -pedantic-errors -Wall -Wextra -O1 -g $FLAGS "$TMP/test.c" -o "$TMP/test$EXE"
"$TMP/test$EXE"
