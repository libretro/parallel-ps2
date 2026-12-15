#!/bin/sh
# PGSHandover.c (what GSRendererPGS::VSync works out around a handover)
# against the code it replaces (reference.hpp, cut from git): the scanout
# options, Ridge Racer V's widened display, the sync slots and the aspect
# ratio, bit for bit.
# Honours CC and CXX: a MinGW build runs under WINE, an AArch64 one under
# qemu. On the host it runs under ASan/UBSan too.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
CXX=${CXX:-c++}
EXE=""
RUN=""
HOST=1
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; HOST=0; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && { HOST=0; RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu"; } ;;
esac
TMP=${TMPDIR:-/tmp}/pgshandover.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

LC=$ROOT/libretro/libretro-common
SRC="$ROOT/pcsx2/GS/Renderers/parallel-gs/PGSHandover.c"
INC="-I$DIR -I$ROOT/pcsx2/GS/Renderers/parallel-gs -I$LC/include"
# (no FMA: the aspect ratio is compared bit for bit)
FLT=-ffp-contract=off
build() # $1 name, then flags
{
	name=$1; shift
	"$CC" -std=c89 -pedantic -Wall -Wextra $FLT "$@" $INC -c "$SRC" -o "$TMP/l.o"
	"$CXX" -std=c++17 -Wall $FLT "$@" $INC "$DIR/main.cpp" "$TMP/l.o" -o "$TMP/$name$EXE" -static-libstdc++ -static-libgcc
}

build pgshandover -O2
$RUN "$TMP/pgshandover$EXE"
if [ "$HOST" = 1 ]; then
	build pgshandover_san -O1 -g -fsanitize=address,undefined -fno-sanitize-recover
	"$TMP/pgshandover_san$EXE" 3000
fi
