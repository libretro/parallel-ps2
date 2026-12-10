#!/bin/sh
# Real counter/configuration rate selection, with unused emulator code discarded.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
TMP=${TMPDIR:-/tmp}/vesarate.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT
ARCH=""; RUN=""; EXE=""; STATIC=""; LTO=""
case "$("$CC" -dumpmachine)" in
 *mingw*) ARCH=-msse4.1; EXE=.exe; STATIC=-static; LTO=-flto; [ "$(uname -s)" = Linux ] && RUN="${WINE:-wine}" ;;
 aarch64*) [ "$(uname -m)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
 x86_64*|i?86*) ARCH=-msse4.1 ;;
esac
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include -I$ROOT/libretro"
INC="$INC -I$ROOT/libretro/libretro-common/include -I$ROOT/3rdparty -I$ROOT/3rdparty/include"
FLAGS="-O2 -g -std=c89 -D_GNU_SOURCE -DPCSX2_CORE -DNDEBUG -Dinline=__inline__ $ARCH $LTO ${SANFLAGS:-}"
FLAGS="$FLAGS -ffunction-sections -fdata-sections -Werror=declaration-after-statement -Werror=implicit-function-declaration"
for name in Counters Pcsx2Config EmuOptions; do
 SOURCE="$ROOT/pcsx2/$name.c"
 [ "$name" != Counters ] || SOURCE="${COUNTERS_SOURCE:-$SOURCE}"
 "$CC" $FLAGS $INC -c "$SOURCE" -o "$TMP/$name.o"
done
"$CC" $FLAGS $INC $STATIC "$DIR/main.c" "$TMP"/*.o -Wl,--gc-sections -lm -o "$TMP/check$EXE"
$RUN "$TMP/check$EXE"
# The same client as C++, linked to the C objects: configuration layout
# and accessor linkage must agree in the renderer's C++ view too.
CXX=${CXX:-$(printf '%s' "$CC" | sed 's/gcc$/g++/;s/clang$/clang++/;s/cc$/c++/')}
CXXFLAGS=$(printf '%s' "$FLAGS" | sed 's/-std=c89/-std=c++17/;s/-Dinline=__inline__//;s/-Werror=declaration-after-statement//;s/-Werror=implicit-function-declaration//')
"$CXX" $CXXFLAGS $INC $STATIC -x c++ "$DIR/main.c" -x none "$TMP"/*.o -Wl,--gc-sections -lm -o "$TMP/check_cpp$EXE"
$RUN "$TMP/check_cpp$EXE"
