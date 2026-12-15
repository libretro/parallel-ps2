#!/bin/sh
# Granite's pipeline records and handoff in C
# (Granite/vulkan/pipeline_records.c): the records' layouts against the
# ones the pipeline list on disk holds (records_reference.hpp, cut from
# git), threads recording at once, and builders handing over while the
# recording thread collects, over libretro-common's
# retro_spsc; again under ASan and TSan where the host has them.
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
TMP=${TMPDIR:-/tmp}/granitepipelinerecords.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

G=$ROOT/pcsx2/GS/parallel-gs/Granite
INC="-I$DIR -I$G/vulkan -I$G/util -I$ROOT/pcsx2/GS/Renderers/Vulkan -I$ROOT/libretro/libretro-common/include \
	-isystem $ROOT/3rdparty/vulkan-headers/include"
"$CC" -std=c89 -Wall -O2 $INC -c "$G/vulkan/pipeline_records.c" -o "$TMP/c.o"
"$CC" -O2 $INC -c "$ROOT/libretro/libretro-common/queues/retro_spsc.c" -o "$TMP/q.o"
"$CXX" -std=c++17 -O2 -Wall -pthread $INC -c "$DIR/main.cpp" -o "$TMP/t.o"
"$CXX" -o "$TMP/granitepipelinerecords$EXE" "$TMP/t.o" "$TMP/c.o" "$TMP/q.o" -pthread -static-libstdc++ -static-libgcc
$RUN "$TMP/granitepipelinerecords$EXE"
# again under ASan where the host has it: an object or segment overrun
if [ -z "$RUN" ] && echo 'int main(void) { return 0; }' | "$CC" -fsanitize=address -x c -o "$TMP/asan_probe" - 2>/dev/null
then
	"$CC" -fsanitize=address,undefined -g -O1 $INC -c "$G/vulkan/pipeline_records.c" -o "$TMP/ca.o"
	"$CC" -fsanitize=address,undefined -g -O1 $INC -c "$ROOT/libretro/libretro-common/queues/retro_spsc.c" -o "$TMP/qa.o"
	"$CXX" -std=c++17 -fsanitize=address,undefined -g -O1 -pthread $INC -c "$DIR/main.cpp" -o "$TMP/ta.o"
	"$CXX" -fsanitize=address,undefined -o "$TMP/granitepipelinerecords_asan" "$TMP/ta.o" "$TMP/ca.o" "$TMP/qa.o" -pthread
	"$TMP/granitepipelinerecords_asan"
	"$CC" -fsanitize=thread -g -O1 $INC -c "$G/vulkan/pipeline_records.c" -o "$TMP/ct.o"
	"$CC" -fsanitize=thread -g -O1 $INC -c "$ROOT/libretro/libretro-common/queues/retro_spsc.c" -o "$TMP/qt.o"
	"$CXX" -std=c++17 -fsanitize=thread -g -O1 -pthread $INC -c "$DIR/main.cpp" -o "$TMP/tt.o"
	"$CXX" -fsanitize=thread -o "$TMP/granitepipelinerecords_tsan" "$TMP/tt.o" "$TMP/ct.o" "$TMP/qt.o" -pthread
	"$TMP/granitepipelinerecords_tsan"
fi
