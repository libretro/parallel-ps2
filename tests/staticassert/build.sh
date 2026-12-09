#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
CC=${CC:-cc}
CXX=${CXX:-c++}
for lang in c c++; do
 case "$lang" in
  c) compiler=$CC; standard=c89 ;;
  c++) compiler=$CXX; standard=c++11 ;;
 esac
 "$compiler" -x "$lang" -std="$standard" -I"$ROOT/libretro/libretro-common/include" -Wall -Wextra -Werror -Wunused-local-typedefs -c "$DIR/main.c" -o "$TMP/test.o"
 for failure in FAIL_FILE FAIL_LOCAL; do
  if "$compiler" -x "$lang" -std="$standard" -D"$failure" -I"$ROOT/libretro/libretro-common/include" -c "$DIR/main.c" -o "$TMP/bad.o" > "$TMP/error.log" 2>&1; then
   echo "FAIL: $lang accepted $failure"
   exit 1
  fi
 done
done
echo 'staticassert: warning-free file/local assertions; false assertions rejected in C89 and C++'
