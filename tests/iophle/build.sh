#!/bin/sh
# Differential checks of versioned IOP module HLE and its LLE fallback.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
CXX=${CXX:-c++}
LC="$ROOT/libretro/libretro-common"
SANFLAGS="${SANFLAGS:-}"
[ -n "$SANITIZER" ] && SANFLAGS="-fsanitize=$SANITIZER"
case "$(uname -s 2>/dev/null)" in
  MINGW*|MSYS*|CYGWIN*) EXE=.exe ;;
  *)                    EXE="" ;;
esac
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/pcsx2/x86 -I$ROOT/common -I$ROOT/common/include -I$ROOT/3rdparty/include -I$LC/include"
DEFS="-D__LIBRETRO__"
OBJ="$DIR/.obj"
rm -rf "$OBJ" && mkdir -p "$OBJ"

LCSRC="file/file_path.c file/file_path_io.c file/retro_dirent.c compat/compat_strl.c
	compat/compat_fnmatch.c compat/fopen_utf8.c encodings/encoding_utf.c string/stdstring.c
	string/rstrtod.c time/rtime.c streams/file_stream.c vfs/vfs_implementation.c"
for c in $LCSRC; do
	"$CC" -O1 -g -w $SANFLAGS $DEFS -I"$LC/include" -c "$LC/$c" -o "$OBJ/lc_$(echo "$c" | tr / _ | sed 's/\.c$//').o"
done
for c in HostFS IopGte; do
	"$CC" -std=gnu89 -O1 -g -w $SANFLAGS $DEFS $INC -c "$ROOT/pcsx2/$c.c" -o "$OBJ/$c.o"
done
SRC="$ROOT/pcsx2/Pcsx2Config.c $ROOT/pcsx2/EmuOptions.c"
for c in R3000A R3000AInterpreter R3000AOpcodeTables IopBios; do
	"$CC" -std=gnu89 -Wall -Wextra -Wno-comment -Wno-unused-parameter -Wno-sign-compare \
		-Werror=declaration-after-statement -O1 -g \
		$SANFLAGS $DEFS $INC -c "$ROOT/pcsx2/$c.c" -o "$OBJ/$c.o" 2>"$OBJ/$c.log" \
		|| { cat "$OBJ/$c.log"; exit 1; }
	[ -s "$OBJ/$c.log" ] && { cat "$OBJ/$c.log"; exit 1; }
	SRC="$SRC $OBJ/$c.o"
done
ARCHFLAGS=
case "$(uname -m)" in x86_64|i?86|amd64) ARCHFLAGS=-msse4.1 ;; esac
"$CXX" -std=c++17 -O1 -g -w $ARCHFLAGS $SANFLAGS $DEFS $INC -o "$DIR/iophle_test$EXE" \
	"$DIR/main.cpp" $SRC "$OBJ"/HostFS.o "$OBJ"/IopGte.o "$OBJ"/lc_*.o -lpthread
rm -rf "$OBJ"

"$DIR/iophle_test$EXE"
