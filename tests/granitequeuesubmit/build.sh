#!/bin/sh
# queue_submit.c (the device's submissions) against the Device code it
# replaces (main.cpp, from git): random runs, every call compared.
# Honours CC and CXX: a MinGW build runs under WINE, an
# AArch64 one under qemu. On the host it runs under ASan/UBSan too.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
CXX=${CXX:-c++}
EXE=""
RUN=""
HOST=1
case "$("$CC" -dumpmachine 2>/dev/null)" in
  *mingw*) EXE=.exe; HOST=0; [ "$(uname -s 2>/dev/null)" = Linux ] && RUN="${WINE:-wine}" ;;
  aarch64*) [ "$(uname -m 2>/dev/null)" != aarch64 ] && { HOST=0; RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu"; } ;;
esac
TMP=${TMPDIR:-/tmp}/granitequeuesubmit.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

G=$ROOT/pcsx2/GS/parallel-gs/Granite
LC=$ROOT/libretro/libretro-common
INC="-I$DIR -I$G/vulkan -I$G/util -I$ROOT/pcsx2/GS/Renderers/Vulkan -I$LC/include -isystem $ROOT/3rdparty/vulkan-headers/include"
build() # $1 name, then flags
{
	name=$1; shift
	"$CC" -std=c89 -pedantic -Wall -Wextra -Wno-long-long "$@" $INC -c "$G/vulkan/queue_submit.c" -o "$TMP/submit.o"
	"$CC" -std=c89 -pedantic -Wall -Wextra -Wno-long-long "$@" $INC -c "$G/vulkan/batch_composer.c" -o "$TMP/batch.o"
	"$CXX" -std=c++17 -Wall "$@" $INC "$DIR/main.cpp" "$TMP/submit.o" "$TMP/batch.o" \
		-o "$TMP/$name$EXE" -static-libstdc++ -static-libgcc
}

build granitequeuesubmit -O2
$RUN "$TMP/granitequeuesubmit$EXE"
if [ "$HOST" = 1 ]; then
	build granitequeuesubmit_san -O1 -g -fsanitize=address,undefined -fno-sanitize-recover
	"$TMP/granitequeuesubmit_san$EXE" 800
fi
