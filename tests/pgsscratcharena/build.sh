#!/bin/sh
# pgs_scratch.c (paraLLEl-GS's scratch arenas) against GSRenderer's
# scratch allocation it replaces (reference.hpp, from git): random runs
# against one fake device, every call, offset, byte written and
# reference count compared. Honours CC and CXX: a MinGW build runs under
# WINE, an AArch64 one under qemu. On the host it runs under ASan/UBSan
# too.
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
TMP=${TMPDIR:-/tmp}/pgsscratcharena.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

P=$ROOT/pcsx2/GS/parallel-gs
LC=$ROOT/libretro/libretro-common
INC="-I$DIR -I$P/gs -I$P/Granite/vulkan -I$P/Granite/util -I$LC/include -isystem $ROOT/3rdparty/vulkan-headers/include"
build() # $1 name, then flags
{
	name=$1; shift
	"$CC" -std=c89 -pedantic -Wall -Wextra -Wno-long-long "$@" $INC -c "$P/gs/pgs_scratch_pool.c" -o "$TMP/pool.o"
	"$CC" -std=c89 -pedantic -Wall -Wextra -Wno-long-long "$@" $INC -c "$P/gs/pgs_scratch.c" -o "$TMP/scratch.o"
	"$CXX" -std=c++17 -Wall "$@" $INC "$DIR/main.cpp" "$TMP/pool.o" "$TMP/scratch.o" -o "$TMP/$name$EXE" \
		-static-libstdc++ -static-libgcc
}

build pgsscratcharena -O2
$RUN "$TMP/pgsscratcharena$EXE"
if [ "$HOST" = 1 ]; then
	build pgsscratcharena_san -O1 -g -fsanitize=address,undefined -fno-sanitize-recover
	"$TMP/pgsscratcharena_san$EXE" 400
fi
