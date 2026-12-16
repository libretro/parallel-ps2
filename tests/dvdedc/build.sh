#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
CC=${CC:-cc}
PYTHON=${PYTHON:-python3}
SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT HUP INT TERM
EXE=
case "$("$CC" -dumpmachine)" in *mingw*) EXE=.exe ;; esac
SANFLAGS=
if [ -n "${SANITIZER:-}" ]; then SANFLAGS="-fsanitize=$SANITIZER -fno-omit-frame-pointer"; fi
"$PYTHON" "$DIR/generate.py" "$SCRATCH/dvdedc.c"
"$CC" -std=c89 -pedantic-errors -Wall -Wextra -Werror -O1 -g $SANFLAGS "$SCRATCH/dvdedc.c" -o "$SCRATCH/dvdedc$EXE"
"$SCRATCH/dvdedc$EXE"
