#!/bin/sh
# paraLLEl-GS on D3D12's variant templates (pgs_dxil_template.c; main.c
# says what is checked). Honours CC: a MinGW build runs under WINE, an
# AArch64 one under qemu.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
EXE=""
RUN=""
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
esac
TMP=${TMPDIR:-/tmp}/pgsdxiltemplate.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

LC=$ROOT/libretro/libretro-common
GS=$ROOT/pcsx2/GS/parallel-gs
"$CC" -std=gnu89 -Wall -O2 -I "$GS/d3d12" -I "$GS/gs" -I "$LC/include" -o "$TMP/pgsdxiltemplate$EXE" \
	"$DIR/main.c" "$GS/d3d12/pgs_dxil_template.c" "$GS/gs/shaders/pgs_dxil_modules.c" \
	"$LC/utils/md5.c" "$LC/encodings/encoding_rzstd.c" "$LC/encodings/encoding_xxh64.c"
$RUN "$TMP/pgsdxiltemplate$EXE"
