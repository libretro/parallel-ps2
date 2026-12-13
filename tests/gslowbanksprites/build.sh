#!/bin/sh
set -eu
cd "$(dirname "$0")"
build="${TMPDIR:-/tmp}/gs-low-bank-sprites-$$"
trap 'rm -f "$build"' EXIT
${CC:-cc} -O2 -std=c89 -pedantic-errors -Wall -Wextra -Werror main.c -o "$build"
"$build"
