#!/bin/sh
set -eu
cd "$(dirname "$0")"
build="${TMPDIR:-/tmp}/rr5-foreground-$$"
trap 'rm -f "$build"' EXIT
${CC:-cc} -std=c89 -pedantic-errors -Wall -Wextra -Werror main.c -o "$build"
"$build"
