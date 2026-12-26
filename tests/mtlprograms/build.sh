#!/bin/sh
# The Metal renderer's functions (GS/Renderers/Metal/GSMetalPrograms.c).
# Nothing is compiled at run time, so a draw whose selector had no
# function, or one that does not do all the selector asks, could not be
# drawn: every value of the fields the choice is made by, and a million
# selectors of any bits, are held to a function that draws them, and to one
# that does in its place until its pipeline is made, and every function to
# a selector that takes it. Then the pipelines made ahead of the first
# frame (GSMetalPipelineKey.c), and the bank the core is built with, as
# macOS has it and as iOS: whole, and compiled from the GLSL in this tree
# (tools/metal/gen_metal_shaders.sh). Needs no Mac. Runnable from ANY
# directory.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
LRC="$ROOT/libretro/libretro-common"
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include -I$LRC/include"
CC=${CC:-cc}
EXE=""
RUN=""
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
esac
TMP=$(mktemp -d "${TMPDIR:-/tmp}/mtlprograms.XXXXXX")
trap 'rm -rf "$TMP"' EXIT

# The renderer's own units as MSVC's C takes them
for f in GSMetalPrograms GSMetalPipelineKey GSMetalBank; do
	"$CC" -std=c89 -pedantic -Wall -Wextra -Wno-long-long -Wno-unused-function -Werror=declaration-after-statement \
		-Dinline=__inline__ -O2 ${SANFLAGS} $INC -c "$ROOT/pcsx2/GS/Renderers/Metal/$f.c" -o "$TMP/$f.o" 2> "$TMP/log" \
		|| { cat "$TMP/log"; exit 1; }
	grep -E "Metal/$f\.[ch]:[0-9]+:[0-9]+: (warning|error)" "$TMP/log" && exit 1
done
"$CC" -O2 -w $INC -c "$LRC/encodings/encoding_rzstd.c" -o "$TMP/rzstd.o"
"$CC" -O2 -w $INC -c "$LRC/encodings/encoding_xxh64.c" -o "$TMP/xxh64.o"
"$CC" -O2 -w $INC -c "$ROOT/pcsx2/GS/Renderers/Deko3D/GSDekoPrograms.c" -o "$TMP/GSDekoPrograms.o"
# (what the utility passes write and the blend equations: GSDevice.c's own)
{
	echo '#include "GS/Renderers/Common/GSDeviceBase.h"'
	tr -d '\r' < "$ROOT/pcsx2/GS/Renderers/Common/GSDevice.c" \
		| sed -n '/^bool gs_shader_convert_has_depth_output/,/^#include "GSHwBlendMap.inl"/p'
} > "$TMP/tables.c"
"$CC" -std=gnu99 -O2 -Wall ${SANFLAGS} $INC -I"$ROOT/pcsx2/GS/Renderers/Common" -c "$TMP/tables.c" -o "$TMP/tables.o"
for ios in "" -DGS_MTL_BANK_IOS; do
	"$CC" -O2 -w $ios ${SANFLAGS} $INC -c "$ROOT/pcsx2/GS/Renderers/Metal/GSMetalBank.c" -o "$TMP/GSMetalBank.o"
	"$CC" -std=gnu99 -O2 -Wall -Wno-unused-function -Wno-unused-variable $ios ${SANFLAGS} $INC "$DIR/main.c" "$TMP"/*.o \
		-o "$TMP/mtlprograms$EXE"
	$RUN "$TMP/mtlprograms$EXE"
done
