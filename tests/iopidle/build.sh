#!/bin/sh
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
case "$(uname -m)" in x86_64|amd64) ;; *) echo 'iopidle: skip native x86-64 reference on this architecture'; exit 0 ;; esac
EXE=
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) EXE=.exe ;; esac
FLAGS="${SANFLAGS:-}"
[ -n "$SANITIZER" ] && FLAGS="-fsanitize=$SANITIZER"
${CC:-cc} -std=gnu89 -O2 -Wall -Wextra -Werror=declaration-after-statement \
 -Werror=implicit-function-declaration $FLAGS -I"$ROOT" -I"$ROOT/pcsx2" -I"$ROOT/common/include" \
 -I"$ROOT/libretro/libretro-common/include" "$DIR/main.c" "$DIR/reference.S" -o "$DIR/iopidle_test$EXE"
"$DIR/iopidle_test$EXE"
