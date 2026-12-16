#!/bin/sh
# pgs_scratch_pool.c (paraLLEl-GS's scratch buffers set aside) against
# the code it replaces (reference.hpp, cut from git): random runs of
# buffers set aside and taken back, submissions and the GPU finishing,
# what is kept and every reference count compared after each step.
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
TMP=${TMPDIR:-/tmp}/pgsscratch.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

LC=$ROOT/libretro/libretro-common
SRC="$ROOT/pcsx2/GS/parallel-gs/gs/pgs_scratch_pool.c"
INC="-I$DIR -I$ROOT/pcsx2/GS/parallel-gs/gs -I$LC/include"
build() # $1 name, then flags
{
	name=$1; shift
	"$CC" -std=c89 -pedantic -Wall -Wextra "$@" $INC -c "$SRC" -o "$TMP/l.o"
	"$CXX" -std=c++17 -Wall "$@" $INC "$DIR/main.cpp" "$TMP/l.o" -o "$TMP/$name$EXE" -static-libstdc++ -static-libgcc
}

build pgsscratch -O2
$RUN "$TMP/pgsscratch$EXE"
if [ "$HOST" = 1 ]; then
	build pgsscratch_san -O1 -g -fsanitize=address,undefined -fno-sanitize-recover
	"$TMP/pgsscratch_san$EXE" 3000
fi
