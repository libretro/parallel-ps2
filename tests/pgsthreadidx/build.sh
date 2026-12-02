#!/bin/sh
# paraLLEl-GS's command-pool thread indices across devices, on the real
# thread_index.c: plain and TSan. MSYS2 MINGW64 builds and runs the plain one.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
LC="$ROOT/libretro/libretro-common"
G="$ROOT/pcsx2/GS/parallel-gs/Granite"
CC=${CC:-cc}
SANFLAGS="${SANFLAGS:-}"

case "$(uname -s 2>/dev/null)" in
  MINGW*|MSYS*|CYGWIN*) WINDOWS=1; EXE=.exe; LIBS="" ;;
  *)                    WINDOWS=0; EXE="";   LIBS="-lpthread" ;;
esac

INC="-I $G/util -I $LC/include"

build() { # output, extra flags
	OBJ="$DIR/.obj_$1"
	rm -rf "$OBJ" && mkdir -p "$OBJ"
	"$CC" -std=c89 -pedantic -Wall $2 $INC -c "$DIR/main.c" -o "$OBJ/main.o"
	"$CC" -w -DHAVE_THREADS $2 $INC -c "$LC/rthreads/rthreads.c" -o "$OBJ/rthreads.o"
	"$CC" -w -DHAVE_THREADS $2 $INC -c "$LC/rthreads/retro_eventcount.c" -o "$OBJ/retro_eventcount.o"
	"$CC" -std=c89 -pedantic -Wall -Wno-long-long $2 $INC -c "$DIR/glue.c" -o "$OBJ/glue.o"
	"$CC" -std=c89 -pedantic -Wall -Wno-long-long $2 $INC -c "$G/util/thread_index.c" -o "$OBJ/thread_index.o"
	"$CC" $2 -o "$DIR/$1$EXE" "$OBJ"/*.o $LIBS
	rm -rf "$OBJ"
}

build pgsthreadidx "-O2 -g $SANFLAGS"
"$DIR/pgsthreadidx$EXE"

if [ "$WINDOWS" != "1" ]; then
	build pgsthreadidx_tsan "-O1 -g -fsanitize=thread"
	"$DIR/pgsthreadidx_tsan"
fi
