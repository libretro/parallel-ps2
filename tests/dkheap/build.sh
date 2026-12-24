#!/bin/sh
# The deko3d renderer's memory (GS/Renderers/Deko3D/GSDekoHeap.c): the
# image heap and the rings, by themselves. No span is given twice, lost or
# refused where it fits, no ring is written where a submission in flight
# still reads. Needs no SDK (tests/dkgl has deko3d's header). Runnable from
# ANY directory.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
LRC="$ROOT/libretro/libretro-common"
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include -I$LRC/include -I$ROOT/tests/dkgl"
CC=${CC:-cc}
EXE=""
RUN=""
SAN=""
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
  x86_64*linux*) SAN="-fsanitize=address,undefined -fno-sanitize-recover=all" ;;
esac
TMP=$(mktemp -d "${TMPDIR:-/tmp}/dkheap.XXXXXX")
trap 'rm -rf "$TMP"' EXIT
"$CC" -std=gnu89 -Wall -Wextra -Werror=declaration-after-statement -O2 -g $SAN $INC \
	-c "$ROOT/pcsx2/GS/Renderers/Deko3D/GSDekoHeap.c" -o "$TMP/heap.o"
"$CC" -std=gnu99 -Wall -O2 -g $SAN $INC -o "$TMP/dkheap$EXE" "$DIR/main.c" "$TMP/heap.o" "$LRC/memmap/memalign.c"
$RUN "$TMP/dkheap$EXE"
