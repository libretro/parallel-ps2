#!/bin/sh
# Boot query must not publish metadata or duplicate detection logs.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
TMP=${TMPDIR:-/tmp}/cdvdbootprobe.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT
ARCH=""; RUN=""; EXE=""; STATIC=""
case "$("$CC" -dumpmachine)" in
 *mingw*) ARCH="-msse4.1 -flto"; EXE=.exe; STATIC=-static; [ "$(uname -s)" = Linux ] && RUN="${WINE:-wine}" ;;
 aarch64*) [ "$(uname -m)" != aarch64 ] && RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
 x86_64*|i?86*) ARCH=-msse4.1 ;;
esac
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include -I$ROOT/libretro/libretro-common/include"
FLAGS="-O2 -g -std=c89 -D_GNU_SOURCE -DPCSX2_CORE -DNDEBUG -Dinline=__inline__ $ARCH ${SANFLAGS:-}"
FLAGS="$FLAGS -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Werror=declaration-after-statement -Werror=implicit-function-declaration"
"$CC" $FLAGS $INC -ffunction-sections -fdata-sections -Dmalloc=probe_malloc -Dfree=probe_free -c "$ROOT/pcsx2/CDVD/CDVDcommon.c" -o "$TMP/common.o"
"$CC" $FLAGS $INC -ffunction-sections -fdata-sections -c "$ROOT/libretro/libretro-common/compat/compat_strl.c" -o "$TMP/strl.o"
"$CC" $FLAGS $INC $STATIC "$DIR/main.c" "$TMP"/*.o -Wl,--gc-sections -o "$TMP/check$EXE"
$RUN "$TMP/check$EXE"
CXX=${CXX:-$(printf '%s' "$CC" | sed 's/gcc$/g++/;s/clang$/clang++/;s/cc$/c++/')}
CXXFLAGS=$(printf '%s' "$FLAGS" | sed 's/-std=c89/-std=c++17/;s/-Dinline=__inline__//;s/-Werror=declaration-after-statement//;s/-Werror=implicit-function-declaration//')
"$CXX" $CXXFLAGS $INC $STATIC -x c++ "$DIR/main.c" -x none "$TMP"/*.o -Wl,--gc-sections -o "$TMP/check_cpp$EXE"
$RUN "$TMP/check_cpp$EXE"
