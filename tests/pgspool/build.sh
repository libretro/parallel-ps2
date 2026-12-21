#!/bin/sh
# paraLLEl-GS's lock-free object pool, slab allocator and deletion list (Granite
# util/slot_pool.c, its slots holding objects as the device's handles do) under threads taking and giving back at once:
# plain, and with TSan and ASan/UBSan where they are there. MSYS2
# MINGW64 builds and runs the plain one.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
LC="$ROOT/libretro/libretro-common"
G="$ROOT/pcsx2/GS/parallel-gs/Granite"
CC=${CC:-cc}
CXX=${CXX:-c++}

case "$(uname -s 2>/dev/null)" in
  MINGW*|MSYS*|CYGWIN*) WINDOWS=1; EXE=.exe; LIBS="" ;;
  *)                    WINDOWS=0; EXE="";   LIBS="-lpthread" ;;
esac

INC="-I $G/util -I $LC/include"
SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT

# $1 output, $2 flags
build() {
	"$CC" -w -DHAVE_THREADS $2 $INC -c "$LC/rthreads/rthreads.c" -o "$SCRATCH/rthreads.o"
	"$CC" -w $2 $INC -c "$LC/memmap/memalign.c" -o "$SCRATCH/memalign.o"
	"$CC" -w -DGRANITE_SLOT_POOL_TEST_HOOK $2 $INC -c "$G/util/slot_pool.c" -o "$SCRATCH/slot_pool.o"
	"$CC" -w $2 $INC -c "$G/util/deferred_list.c" -o "$SCRATCH/deferred_list.o"
	"$CXX" -std=c++17 -Wall -DHAVE_THREADS $2 $INC -o "$SCRATCH/$1$EXE" "$DIR/main.cpp" \
		"$SCRATCH/memalign.o" "$SCRATCH/slot_pool.o" "$SCRATCH/deferred_list.o" "$SCRATCH/rthreads.o" $LIBS
}

build pgspool "-O2 -g"
"$SCRATCH/pgspool$EXE" 200000

if [ "$WINDOWS" = 0 ]; then
	if build pgspool_tsan "-O1 -g -fsanitize=thread" 2> /dev/null; then
		TSAN_OPTIONS="halt_on_error=1 exitcode=66" "$SCRATCH/pgspool_tsan" 20000
	else
		echo "pgspool: TSan build unavailable, skipped"
	fi
	if build pgspool_asan "-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all" 2> /dev/null; then
		"$SCRATCH/pgspool_asan" 50000
	else
		echo "pgspool: ASan build unavailable, skipped"
	fi
fi
echo "pgspool: ok"
