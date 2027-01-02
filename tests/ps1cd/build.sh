#!/bin/sh
# The PS1 CD-ROM's data register, DMA, state and sector timing
# (pcsx2/CDVD/Ps1CD.c), linked whole with what it reaches stubbed: see
# main.c. C89; plain, with ASan/UBSan where they are there.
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
TMP=${TMPDIR:-/tmp}/ps1cd.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT
"$CC" -std=gnu89 -O1 -g -Wall -Wno-unused-function -Werror=declaration-after-statement -D__LIBRETRO__ $SAN $INC \
	-o "$TMP/ps1cd$EXE" "$DIR/main.c" "$ROOT/pcsx2/CDVD/Ps1CD.c"
$RUN "$TMP/ps1cd$EXE"
