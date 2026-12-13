#!/bin/sh
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
${CC:-cc} -std=c89 -pedantic -Wall -Wextra -Werror -O2 "$DIR/main.c" -o "$TMP/test"
"$TMP/test"
if [ -z "${CC:-}" ]; then
 cc -std=c89 -pedantic -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined "$DIR/main.c" -o "$TMP/sanitize"
 "$TMP/sanitize"
fi
