#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
${CC:-cc} -std=c89 -pedantic -Wall -Wextra -Werror -O2 ${SANFLAGS:-} "$DIR/main.c" -o "$TMP/test"
"$TMP/test"
