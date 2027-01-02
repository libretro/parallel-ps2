#!/bin/sh
# VDEC's result held to the manual's rule and to the standard's tables:
# see vdec.c. The real decoder (pcsx2/IPU/IPU_MultiISA.c) is included
# whole, with the kernels it links.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$DIR"
INC="$INC -I$ROOT/libretro/libretro-common/include -I$ROOT/3rdparty -I$ROOT/3rdparty/include"
ARCH=""
RUN=""
case "$("$CC" -dumpmachine 2>/dev/null)" in
  x86_64*|i?86*) ARCH="-msse4.1" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
esac
TMP=${TMPDIR:-/tmp}/ipuvdec.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT
for k in ipu_idct yuv2rgb IPUdither ipu_csc ipu_tables; do
	"$CC" -O2 -std=gnu89 $ARCH $INC -c "$ROOT/pcsx2/IPU/$k.c" -o "$TMP/$k.o"
done
"$CC" -O2 -std=gnu89 -Wall -Wno-unused-function -Werror=declaration-after-statement $ARCH $SANFLAGS $INC \
	-c "$DIR/vdec.c" -o "$TMP/vdec.o"
"$CC" $SANFLAGS "$TMP/vdec.o" "$TMP/ipu_idct.o" "$TMP/yuv2rgb.o" "$TMP/IPUdither.o" "$TMP/ipu_csc.o" \
	"$TMP/ipu_tables.o" -o "$TMP/vdec"
$RUN "$TMP/vdec"
