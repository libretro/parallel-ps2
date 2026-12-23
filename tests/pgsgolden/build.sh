#!/bin/sh
# Every swdraw case on paraLLEl-GS, its last picture against the one the
# renderer drew before (golden.txt: case and hash a line). swdraw's cases
# mostly set no video mode, and paraLLEl-GS's scanout shows none then: the
# suites compared its pictures in a few cases only. Here each case gets
# NTSC (SWDRAW_NTSC) where it sets no mode of its own.
#
# wrap_gradient is left out: its strip, 2048 rows, wraps GS memory and
# writes addresses twice in one primitive, and which write paraLLEl-GS's
# tiles, shaded in parallel, leave last is not the same every run (swdraw
# holds the software renderer to it).
#
# A changed picture is a regression, or a fix: PGSGOLDEN_WRITE=1 writes
# golden.txt from the run, to be read over before it goes in. The cases
# run as many at a time as there are processors (PGSGOLDEN_JOBS).
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)

case "$(uname -s)" in
	MINGW*|MSYS*|CYGWIN*) CORE="$ROOT/pcsx2_libretro.dll";   LIBS="" ;;
	Darwin)               CORE="$ROOT/pcsx2_libretro.dylib"; LIBS="" ;;
	*)                    CORE="$ROOT/pcsx2_libretro.so";    LIBS="-ldl -rdynamic" ;;
esac
CORE=${LRPS2_CORE:-$CORE}

if [ "${1:-}" = --one ]; then
	c=$2
	d=$(mktemp -d "$SCRATCH/run.XXXXXX")
	fr=$(SWDRAW_NTSC=1 "$SCRATCH/swdraw" --bios "$d/$c.bin" $c | sed -n 's/^frames //p')
	[ -n "$fr" ] && [ "$fr" -gt 40 ] || fr=40
	h=$(VN_HASH_RGB=1 VN_HASH_IMAGE=1 VN_FRAMES=$fr VN_IDLE_BIOS=1 LRPS2_BIOS="$d/$c.bin" VN_RENDERER=paraLLEl-GS \
		timeout 300 "$SCRATCH/vknegotiate" "$CORE" "$d" v2 2> /dev/null |
		sed -n 's/.*image: \([0-9x]*\), hash \([0-9a-f]*\).*/\1:\2/p')
	echo "$c ${h:-none}" > "$SCRATCH/$c.hash"
	rm -rf "$d"
	exit 0
fi

if [ ! -f "$CORE" ]; then
	echo "skip: no core at $CORE (build it, or set LRPS2_CORE)"
	exit 0
fi

SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT
export SCRATCH CORE
${CC:-cc} -std=c89 -pedantic -Wall -Wno-long-long -O2 \
	-I "$ROOT/libretro/libretro-common/include" \
	-o "$SCRATCH/swdraw" "$ROOT/tests/swdraw/main.c" $LIBS
${CC:-cc} -std=c99 -pedantic -Wall -O2 \
	-I "$ROOT/libretro/libretro-common/include" \
	-isystem "$ROOT/3rdparty/vulkan-headers/include" \
	-o "$SCRATCH/vknegotiate" "$ROOT/tests/vknegotiate/main.c" $LIBS

CASES=$(cut -d' ' -f1 "$DIR/golden.txt")
JOBS=${PGSGOLDEN_JOBS:-$(nproc 2>/dev/null || echo 2)}
for c in $CASES; do echo "$c"; done | xargs -P "$JOBS" -I{} sh "$DIR/build.sh" --one {}

# More samples asked for than the driver has room to bind their copies:
# lavapipe takes 16 samples with vectors of 512 bits, but binds 128 MiB at
# most, and 16 samples' local memory is 144. The renderer has to settle for
# fewer, and the case, drawn on pixel edges, comes out as it does at one.
# (Not under tests/pgsdxilrt, whose DXIL is for waves of 8.)
SWDRAW_NTSC=1 "$SCRATCH/swdraw" --bios "$SCRATCH/rate.bin" sw_clamp > /dev/null
rate()
{
	LP_NATIVE_VECTOR_WIDTH=512 VN_OPTIONS="pcsx2_pgs_ssaa=$1" \
		VN_HASH_RGB=1 VN_HASH_IMAGE=1 VN_FRAMES=40 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/rate.bin" VN_RENDERER=paraLLEl-GS \
		timeout 300 "$SCRATCH/vknegotiate" "$CORE" "$SCRATCH" v2 2> /dev/null |
		sed -n 's/.*image: \([0-9x]*\), hash \([0-9a-f]*\).*/\1:\2/p'
}
one=skipped
most=skipped
if [ -z "${VN_GIPA_HOOK:-}" ]; then
	one=$(rate Native)
	most=$(rate "16x SSAA (can high-res)")
fi
if [ -z "$one" ] || [ "$one" != "$most" ]; then
	echo "FAIL: 16x SSAA past the driver's binding limit: ${most:-none}, not ${one:-none}"
	exit 1
fi

if [ "${PGSGOLDEN_WRITE:-0}" = 1 ]; then
	for c in $CASES; do cat "$SCRATCH/$c.hash"; done > "$DIR/golden.txt"
	echo "pgsgolden: wrote $(wc -l < "$DIR/golden.txt") pictures"
	exit 0
fi

failed=0
n=0
for c in $CASES; do
	want=$(sed -n "s/^$c //p" "$DIR/golden.txt")
	got=$(cut -d' ' -f2 "$SCRATCH/$c.hash")
	n=$((n + 1))
	if [ "$got" != "$want" ]; then
		echo "  FAIL: $c on paraLLEl-GS draws $got, not $want"
		failed=1
	fi
done
[ $failed = 0 ] || exit 1
echo "pgsgolden: $n pictures on paraLLEl-GS as before"
