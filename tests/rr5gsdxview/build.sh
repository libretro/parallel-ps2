#!/bin/sh
set -eu
cd "$(dirname "$0")"
build="${TMPDIR:-/tmp}/rr5-gsdx-view-$$"
trap 'rm -f "$build"' EXIT
${CC:-cc} -std=c89 -pedantic-errors -Wall -Wextra -Werror driver.c -o "$build"
"$build"
