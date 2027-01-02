#!/bin/sh
# The PS1 GPU's DMA channel through the PGIF (pcsx2/ps2/pgif.c), linked
# whole with IOP memory and the interrupt lines stubbed: see main.c. C89;
# plain, with ASan/UBSan where they are there.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
SAN="${SANFLAGS:-}"
RUN=""
EXE=""
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
  x86_64*linux*) [ -z "$SAN" ] && SAN="-fsanitize=address,undefined -fno-sanitize-recover=all" ;;
esac
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include -I$ROOT/3rdparty/include -I$ROOT/libretro/libretro-common/include"
TMP=${TMPDIR:-/tmp}/pgif.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT
"$CC" -std=gnu89 -O1 -g -Wall -Wno-unused-function -Werror=declaration-after-statement -D__LIBRETRO__ $SAN $INC \
	-o "$TMP/pgif$EXE" "$DIR/main.c" "$ROOT/pcsx2/ps2/pgif.c"
$RUN "$TMP/pgif$EXE"
