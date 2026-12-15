#!/bin/sh
# PGSPipelineList.c (paraLLEl-GS's list of the pipelines in use) against
# the GSRendererPGS code it replaces (reference.hpp, cut from git): merges
# the same, the version 7 file read back with its records lent from the
# buffer at their alignment, the version 6 file and damaged ones refused.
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
TMP=${TMPDIR:-/tmp}/pgspipelinelist.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

LC=$ROOT/libretro/libretro-common
SRC="$ROOT/pcsx2/GS/Renderers/parallel-gs/PGSPipelineList.c"
INC="-I$DIR -I$ROOT/pcsx2/GS/Renderers/parallel-gs -I$LC/include"
# (the CRC32 and what it reaches)
DEPS="$LC/encodings/encoding_crc32.c $LC/features/features_cpu.c $LC/time/rtime.c $LC/compat/compat_strl.c"

build() # $1 name, then flags
{
	name=$1; shift
	"$CC" -std=c89 -pedantic -Wall -Wextra "$@" $INC -c "$SRC" -o "$TMP/l.o"
	objs="$TMP/l.o"
	n=0
	for d in $DEPS; do
		n=$((n + 1))
		"$CC" "$@" $INC -c "$d" -o "$TMP/d$n.o"
		objs="$objs $TMP/d$n.o"
	done
	"$CXX" -std=c++17 -Wall "$@" $INC "$DIR/main.cpp" $objs -o "$TMP/$name$EXE" -static-libstdc++ -static-libgcc
}

build pgspipelinelist -O2
$RUN "$TMP/pgspipelinelist$EXE"
if [ "$HOST" = 1 ]; then
	build pgspipelinelist_san -O1 -g -fsanitize=address,undefined -fno-sanitize-recover
	"$TMP/pgspipelinelist_san$EXE" 3000
fi
