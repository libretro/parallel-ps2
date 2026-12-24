#!/bin/sh
# The deko3d renderer's programs (GS/Renderers/Deko3D/GSDekoPrograms.c).
# A console compiles nothing, so a draw whose selector had no program, or
# one that does not do all the selector asks, could not be drawn: every
# value of the fields the choice is made by, and a million selectors of
# any bits, are held to a program that draws them, and every program to a
# selector that takes it. Then the banks the core is built with, the
# Switch's and the Switch 2's: whole, and compiled from the GLSL in this
# tree (tools/deko3d/gen_deko3d_shaders.sh). Needs no SDK. Runnable from
# ANY directory.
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
TMP=$(mktemp -d "${TMPDIR:-/tmp}/dkprograms.XXXXXX")
trap 'rm -rf "$TMP"' EXIT

# The renderer's own units as MSVC's C takes them
for f in GSDekoPrograms GSDekoBank; do
	"$CC" -std=c89 -pedantic -Wall -Wextra -Wno-long-long -Wno-unused-function -Werror=declaration-after-statement \
		-Dinline=__inline__ -O2 ${SANFLAGS} $INC -c "$ROOT/pcsx2/GS/Renderers/Deko3D/$f.c" -o "$TMP/$f.o" 2> "$TMP/log" \
		|| { cat "$TMP/log"; exit 1; }
	grep -E "Deko3D/$f\.[ch]:[0-9]+:[0-9]+: (warning|error)" "$TMP/log" && exit 1
done
"$CC" -O2 -w $INC -c "$LRC/encodings/encoding_rzstd.c" -o "$TMP/rzstd.o"
"$CC" -O2 -w $INC -c "$LRC/encodings/encoding_xxh64.c" -o "$TMP/xxh64.o"
for s2 in "" -D__SWITCH2__; do
	arg='" "'
	[ -n "$s2" ] && arg='" drako3d"'
	"$CC" -O2 -w $s2 ${SANFLAGS} $INC -c "$ROOT/pcsx2/GS/Renderers/Deko3D/GSDekoBank.c" -o "$TMP/GSDekoBank.o"
	"$CC" -std=gnu99 -O2 -Wall -Wno-unused-function $s2 "-DBANK_ARG=$arg" ${SANFLAGS} $INC "$DIR/main.c" "$TMP"/*.o \
		-o "$TMP/dkprograms$EXE"
	$RUN "$TMP/dkprograms$EXE"
done
