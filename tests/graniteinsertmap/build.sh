#!/bin/sh
# Granite's insert-only map in C (Granite/util/insert_map.c, under
# Util::InsertOnlyHashMap) against the C++ map it replaced
# (insert_map_reference.hpp, cut from git), on one thread; then threads
# racing inserts and lookups of the same keys on the new one. The aligned
# allocator is the test's own, counting what is live.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
CXX=${CXX:-c++}
EXE=""
RUN=""
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
esac
TMP=${TMPDIR:-/tmp}/graniteinsertmap.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

G=$ROOT/pcsx2/GS/parallel-gs/Granite
INC="-I$DIR -I$G/vulkan -I$G/util -I$ROOT/pcsx2/GS/parallel-gs/gs -I$ROOT/tests/ref_granite_cxx -I$ROOT/pcsx2/GS/Renderers/Vulkan -I$ROOT/libretro/libretro-common/include \
	-isystem $ROOT/3rdparty/vulkan-headers/include"
"$CC" -std=c89 -pedantic -Wall -Wextra -O2 $INC -c "$G/util/insert_map.c" -o "$TMP/c.o"
"$CXX" -std=c++17 -O2 -Wall -pthread $INC -c "$DIR/main.cpp" -o "$TMP/t.o"
"$CXX" -o "$TMP/graniteinsertmap$EXE" "$TMP/t.o" "$TMP/c.o" -pthread -static-libstdc++ -static-libgcc
$RUN "$TMP/graniteinsertmap$EXE"
# again under ASan where the host has it: an object or segment overrun
if [ -z "$RUN" ] && echo 'int main(void) { return 0; }' | "$CC" -fsanitize=address -x c -o "$TMP/asan_probe" - 2>/dev/null
then
	"$CC" -fsanitize=address,undefined -g -O1 $INC -c "$G/util/insert_map.c" -o "$TMP/ca.o"
	"$CXX" -std=c++17 -fsanitize=address,undefined -g -O1 -pthread $INC -c "$DIR/main.cpp" -o "$TMP/ta.o"
	"$CXX" -fsanitize=address,undefined -o "$TMP/graniteinsertmap_asan" "$TMP/ta.o" "$TMP/ca.o" -pthread
	ASAN_OPTIONS=detect_leaks=0 "$TMP/graniteinsertmap_asan" 100 20
fi
