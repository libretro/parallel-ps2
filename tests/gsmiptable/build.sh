#!/bin/sh
# GS/GSMipTable.h (the MIPTBP1 a TEX0 write loads with MTBA set, shared by
# GSState and paraLLEl-GS) against GSState's code it replaces, cut from
# git, and its bits a pixel against GS/GSPsm.c's table. Honours CC: a
# MinGW build runs under WINE, an AArch64 one under qemu; on the host it
# runs under ASan/UBSan too.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
LC="$ROOT/libretro/libretro-common"
CC=${CC:-cc}
EXE=""
RUN=""
HOST=1
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; HOST=0; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && { HOST=0; RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu"; } ;;
esac
TMP=${TMPDIR:-/tmp}/gsmiptable.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

C89="-std=gnu89 -Wall -Werror=declaration-after-statement -Werror=implicit-function-declaration"
INC="-I$DIR -I$ROOT -I$ROOT/pcsx2 -I$ROOT/common/include -I$ROOT/3rdparty/include -I$LC/include"
SRC="$DIR/main.c $ROOT/pcsx2/GS/GSPsm.c $ROOT/pcsx2/GS/GSTables.c"
"$CC" -std=c89 -pedantic -Wall -Wextra -x c -c "$ROOT/pcsx2/GS/GSMipTable.h" -o "$TMP/h.o"
"$CC" $C89 -O2 $INC -o "$TMP/gsmiptable$EXE" $SRC
$RUN "$TMP/gsmiptable$EXE"
if [ "$HOST" = 1 ]; then
	"$CC" $C89 -std=gnu99 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all $INC -o "$TMP/gsmiptable_san" $SRC
	"$TMP/gsmiptable_san"
fi
