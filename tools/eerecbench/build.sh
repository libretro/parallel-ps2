#!/bin/sh
# Build and run eerecbench against ROOT (default: this checkout).
#   sh tools/eerecbench/build.sh                    this tree
#   ROOT=/other/checkout sh tools/eerecbench/build.sh before-and-after
# x86-64 only.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=${ROOT:-$(CDPATH= cd -- "$DIR/../.." && pwd)}
CC=${CC:-cc}
INC="-I $ROOT -I $ROOT/pcsx2 -I $ROOT/common -I $ROOT/common/include -I $ROOT/3rdparty/include -I $ROOT/libretro/libretro-common/include"
OBJ=$(mktemp -d)
trap 'rm -rf "$OBJ"' EXIT
for c in x86/iMMI x86/iFPU x86/ix86-32/iR5900Templates x86/ix86-32/iCore-32 x86/iCore; do
	"$CC" -std=gnu89 -O2 -w -D__LIBRETRO__ $INC -c "$ROOT/pcsx2/$c.c" -o "$OBJ/$(basename $c).o"
done
"$CC" -std=gnu89 -O2 -w -D__LIBRETRO__ $INC -I "$DIR" -c "$DIR/main.c" -o "$OBJ/main.o"
"$CC" -o "$OBJ/eerecbench" "$OBJ"/*.o
"$OBJ/eerecbench" "$ROOT"
