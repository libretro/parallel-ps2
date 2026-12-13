#!/bin/sh
set -eu
cd "$(dirname "$0")"
build="${TMPDIR:-/tmp}/rr5-ui-edges-$$"
trap 'rm -f "$build"' EXIT
${CC:-cc} ${SANFLAGS:-} -O2 -std=c89 -pedantic-errors -Wall -Wextra -Werror main.c -lm -o "$build"
"$build"
