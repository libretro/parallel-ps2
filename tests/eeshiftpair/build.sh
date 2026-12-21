#!/bin/sh
# EE constant shifts and masks as AArch64 bitfield moves
# (pcsx2/arm64/aR5900ShiftPair.h): every shift and low-mask ANDI pair on
# one register checked against the EE's semantics, and SLL/SRL/SRA alone.
#
# The model runs on any host: plain and sanitized on Linux, for mingw-w64
# under wine. As an AArch64 program (under qemu when CC is that) the moves
# are also emitted and run, with ANDI by every mask. Runnable from ANY
# directory.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
EXE=""
RUN=""
SAN="${SANFLAGS:-}"
STATIC=""
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; STATIC=-static; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
  x86_64*linux*) [ -z "$SAN" ] && SAN="-fsanitize=address,undefined -fno-sanitize-recover=all" ;;
esac
TMP=${TMPDIR:-/tmp}/eeshiftpair.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/libretro/libretro-common/include"
C89="-std=c89 -pedantic -Wno-long-long -Wall -Wextra -Werror=declaration-after-statement -Werror=implicit-function-declaration"

"$CC" $C89 -O2 -g $SAN $INC -c "$ROOT/pcsx2/arm64/a64emit.c" -o "$TMP/a64emit.o"
"$CC" $C89 -D_DEFAULT_SOURCE -O1 -g $SAN $INC -c "$DIR/main.c" -o "$TMP/main.o"
"$CC" $SAN $STATIC -o "$TMP/eeshiftpair$EXE" "$TMP/main.o" "$TMP/a64emit.o"
$RUN "$TMP/eeshiftpair$EXE"
