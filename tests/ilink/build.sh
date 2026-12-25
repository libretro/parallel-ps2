#!/bin/sh
# The i.LINK cable to other consoles.
#
# First the controller and its port against a frontend of the test's own
# (main.c), which needs nothing.
#
# Then whole consoles, when there is what it takes: the built core
# (pcsx2_libretro.so at the top of the tree, or LRPS2_CORE), a RetroArch
# checkout for its link harness (LRPS2_RETROARCH), and a clang that makes
# MIPS code with lld for the guest image (guest.c, start.S), which is its
# own BIOS. Two consoles (ilink.scn, and dma.scn with the blocks moved by
# DMA) and three (three.scn) each run six
# times, as the harness's "make proof" does: the same frames, sound and
# states whichever console runs first, and from a state taken with packets
# on the cable, in a new process and in the running one.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
LC="$ROOT/libretro/libretro-common"
SANFLAGS="${SANFLAGS:-}"
[ -n "$SANITIZER" ] && SANFLAGS="-fsanitize=$SANITIZER"
EXE=
RUN=
LIBS=-lpthread
case "$CC" in *mingw*) EXE=.exe; RUN=${WINE:-}; LIBS="-static -lsynchronization -lwinmm" ;; esac

C89="-std=c89 -pedantic -Werror=pedantic -Werror=declaration-after-statement -Wno-long-long -Wall -Wextra"
case "$("$CC" --version 2>/dev/null)" in *clang*) C89="$C89 -Wno-c99-extensions" ;; esac
GNU89="-std=gnu89 -Wall -Wno-comment -Werror=declaration-after-statement"
INC="-I$ROOT/pcsx2 -I$ROOT -I$ROOT/common -isystem $LC/include -D__LIBRETRO__ -DHAVE_THREADS"
OBJ=$(mktemp -d)
trap 'rm -rf "$OBJ"' EXIT
# The IOP headers the units read are gnu89; the units' own code is C89.
for src in "$ROOT/pcsx2/FireWire/fw_bus.c" "$ROOT/pcsx2/FireWire/fw_cable.c" "$ROOT/pcsx2/FW.c" "$DIR/main.c"; do
	"$CC" $GNU89 -O2 -g $SANFLAGS $INC -c "$src" -o "$OBJ/$(basename "$src" .c).o"
done
for src in rthreads/rthreads.c rthreads/retro_eventcount.c compat/compat_strl.c; do
	[ -f "$LC/$src" ] || continue
	"$CC" -std=gnu99 -O2 -g -w $SANFLAGS -DHAVE_THREADS -I$LC/include -c "$LC/$src" -o "$OBJ/lc_$(basename "$src" .c).o"
done
"$CC" $SANFLAGS -o "$OBJ/ilink_test$EXE" "$OBJ"/*.o $LIBS
$RUN "$OBJ/ilink_test$EXE"

CORE=${LRPS2_CORE:-$ROOT/pcsx2_libretro.so}
HARNESS=${LRPS2_RETROARCH:-}/samples/link/harness
if [ ! -f "$CORE" ] || [ ! -f "$HARNESS/Makefile" ]; then
	echo "skip: whole consoles (needs the built core and LRPS2_RETROARCH, a RetroArch checkout)"
	exit 0
fi
MIPSCC=${MIPSCC:-clang}
if ! "$MIPSCC" --print-targets 2>/dev/null | grep -q mipsel || ! command -v ld.lld >/dev/null; then
	echo "skip: whole consoles (needs clang for mipsel, and lld)"
	exit 0
fi
MIPS="--target=mipsel-none-elf -march=mips1 -mabi=32 -mno-abicalls -fno-pic -G0 -ffreestanding -nostdlib"
BIOS="$OBJ/sys/pcsx2/bios"
mkdir -p "$BIOS"
"$MIPSCC" $MIPS -c "$DIR/start.S" -o "$OBJ/start.elfo" 2>/dev/null
# 4 MiB images, as a BIOS is: the blocks by the processor, and by DMA.
for image in ilink ilink_dma; do
	DEFS=
	[ $image = ilink_dma ] && DEFS=-DGUEST_DMA
	"$MIPSCC" $MIPS $DEFS -std=gnu89 -Wall -Wextra -O2 -fno-builtin -c "$DIR/guest.c" -o "$OBJ/guest.elfo" 2>"$OBJ/warn" \
		|| { cat "$OBJ/warn"; exit 1; }
	ld.lld -m elf32ltsmip --oformat binary -T "$DIR/guest.ld" -o "$OBJ/guest.bin" "$OBJ/start.elfo" "$OBJ/guest.elfo"
	dd if=/dev/zero of="$BIOS/lrps2_$image.bin" bs=1048576 count=4 2>/dev/null
	dd if="$OBJ/guest.bin" of="$BIOS/lrps2_$image.bin" conv=notrunc 2>/dev/null
done
for scn in ilink three dma; do
	# (its own make: neither this script's compiler nor its jobs)
	if ! env -u MAKEFLAGS -u MAKELEVEL CC=cc make -C "$HARNESS" proof PROOF="$DIR/$scn.scn" \
			BUILD_DIR="$OBJ/harness" BIND="ps2=$CORE sys=$OBJ/sys" >"$OBJ/log" 2>&1; then
		grep -v '^cc ' "$OBJ/log" | tail -20
		echo "  FAIL: $scn.scn"
		exit 1
	fi
	echo "  $scn.scn: six runs alike"
done
