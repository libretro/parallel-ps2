#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
${CC:-cc} -O2 -std=c89 -pedantic-errors -Wall -Wextra -Werror "$DIR/main.c" -o "$TMP/test"
"$TMP/test"
