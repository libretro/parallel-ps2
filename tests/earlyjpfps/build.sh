#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
FLAGS="${SANFLAGS:-}"
[ -n "${SANITIZER:-}" ] && FLAGS="-fsanitize=$SANITIZER -fno-sanitize-recover=all"
${CC:-cc} -std=c89 -pedantic -Wall -Wextra -Werror -O1 $FLAGS -I"$ROOT/patch_manager/ttt" "$DIR/main.c" -o "$TMP/test"
"$TMP/test" 40DA9BB8
"$TMP/test" 844B58EE

"$TMP/test" 40DA9BB8 --loader10000
"$TMP/test" 844B58EE --loader10000

${CC:-cc} -std=c99 -O1 -Wall -Wextra -Werror $FLAGS  "$DIR/menu.c" -o "$TMP/menu"
"$TMP/menu"

${CC:-cc} -std=c99 -O1 -Wall -Wextra -Werror $FLAGS -DTTT_EARLY_REV200 "$DIR/menu.c" -o "$TMP/menu"
"$TMP/menu"
