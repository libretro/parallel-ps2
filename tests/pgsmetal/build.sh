#!/bin/sh
# paraLLEl-GS on Metal (main.c says how): every swdraw case drawn on a Metal
# frontend, against tests/pgsgolden's pictures, which Vulkan drew.
#
# On Linux no Mac is needed: mtlsim.c is a Metal, and an Objective-C
# runtime, that runs the AIR the core makes of the renderer's SPIR-V in
# software, its SIMD groups too, and holds it to Metal's rules (what has to
# be bound, what a texture or a buffer spans, who owns an object, what may
# be written while the GPU reads it, which dispatches wait for which). What
# it cannot show is whether Apple's Metal takes that AIR, and what its GPUs
# draw. A picture that is not Vulkan's to the bit is held to it a pixel at a
# time: lavapipe, which drew those, puts a product and a sum in another
# order where GLSL lets it, and that is one in 255 here and there.
#
# On a Mac the same runs on its own Metal, and the pictures are held to
# those a run on Linux left (PGSMETAL_KEEP there, PGSMETAL_REFERENCE here).
# A GPU that does not say it is of the A14's and M1's family is tried all
# the same (LRPS2_PGS_METAL_ANY_GPU): GitHub's Macs have one.
#
# PGSMETAL_CORE: the core, on a Mac made as it is, on Linux with
#   make HAVE_METAL=1 METAL_INCDIR=tests/mtlsim METAL_LIBS=-Wl,-z,undefs
# (the harness has the runtime's symbols). PGSMETAL_CASES: some of the
# cases. PGSMETAL_JOBS: cases at a time. SANFLAGS builds the harness with
# it, for a core that is.
#
# Linux needs an LLVM that reads AIR (llvm-dis, opt) and its clang, and for
# the pictures a Vulkan driver (lavapipe in CI).
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
OS=$(uname -s)
# what the core says of any run here: no BIOS settings yet
USUAL="MEC file\|NVRAM"

# --one <case>: its picture, and with --vulkan the one it is held to
if [ "${1:-}" = --one ]; then
	c=$2
	d=$SCRATCH/$c.run
	mkdir -p "$d"
	frames=$(SWDRAW_NTSC=1 "$SCRATCH/swdraw" --bios "$d/case.bin" "$c" | sed -n 's/^frames //p')
	[ -n "$frames" ] && [ "$frames" -gt 40 ] || frames=40
	rc=0
	PM_FRAMES=$frames PM_DUMP="$KEEP/$c.metal.ppm" PM_OPTIONS=$PM_OPTIONS $LIMIT \
		"$SCRATCH/pgsmetal" "$CORE" "$d" "$d/case.bin" > "$SCRATCH/$c.log" 2>&1 || rc=$?
	if [ $rc = 77 ]; then
		echo none > "$SCRATCH/$c.hash"
		touch "$SCRATCH/no-device"
	elif [ $rc != 0 ] || ! grep -q "^pgsmetal: ok" "$SCRATCH/$c.log" ||
			grep -v "$USUAL" "$SCRATCH/$c.log" | grep -q "^Metal: \|Failed to"; then
		echo "failed $rc" > "$SCRATCH/$c.hash"
	else
		sed -n 's/.*image: \([0-9x]*\), hash \([0-9a-f]*\).*/\1:\2/p' "$SCRATCH/$c.log" > "$SCRATCH/$c.hash"
	fi
	if [ "$(cat "$SCRATCH/$c.hash")" != "$(sed -n "s/^$c //p" "$GOLDEN")" ] && [ "$OS" != Darwin ]; then
		# (the last picture of those the run shows)
		VN_DUMP=$((frames - 1)) VN_DUMP_DIR=$d VN_FRAMES=$frames VN_IDLE_BIOS=1 LRPS2_BIOS="$d/case.bin" \
			VN_OPTIONS=$PM_OPTIONS VN_RENDERER=paraLLEl-GS $LIMIT "$SCRATCH/vknegotiate" "$CORE" "$d" v2 \
			> "$SCRATCH/$c.vulkan.log" 2>&1 || true
		[ ! -f "$d/$((frames - 1)).ppm" ] || mv "$d/$((frames - 1)).ppm" "$KEEP/$c.vulkan.ppm"
	elif [ "$OS" != Darwin ]; then
		cp "$KEEP/$c.metal.ppm" "$KEEP/$c.vulkan.ppm"
	fi
	rm -rf "$d"
	exit 0
fi

CC=${CC:-cc}
GOLDEN=${PGSMETAL_GOLDEN:-$ROOT/tests/pgsgolden/golden.txt}
case "$OS-$(uname -m)" in
	Darwin-*) CORE=${PGSMETAL_CORE:-$ROOT/pcsx2_libretro.dylib} ;;
	Linux-x86_64)
		CORE=${PGSMETAL_CORE:-$ROOT/pcsx2_libretro.so}
		for t in clang llvm-dis opt python3; do
			command -v "$t" > /dev/null || { echo "pgsmetal: skip: no $t"; exit 0; }
		done ;;
	*) echo "pgsmetal: skip: a Mac, or x86-64 Linux"; exit 0 ;;
esac
[ -f "$CORE" ] || { echo "pgsmetal: skip: no core with Metal (PGSMETAL_CORE)"; exit 0; }

SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT
KEEP=${PGSMETAL_KEEP:-$SCRATCH/pictures}
mkdir -p "$KEEP"
LIMIT=
! command -v timeout > /dev/null || LIMIT="timeout 1200"
PM_OPTIONS=${PGSMETAL_OPTIONS:-}
MTLSIM_NATIVE=$DIR/air_native.py
MTLSIM_CACHE=$SCRATCH/air
LRPS2_PGS_METAL_ANY_GPU=1
export SCRATCH KEEP CORE GOLDEN LIMIT PM_OPTIONS MTLSIM_NATIVE MTLSIM_CACHE LRPS2_PGS_METAL_ANY_GPU

INC="-I$ROOT/libretro/libretro-common/include"
"$CC" -std=c89 -pedantic -Wall -Wno-long-long -O2 $INC -o "$SCRATCH/swdraw" "$ROOT/tests/swdraw/main.c" \
	$([ "$OS" = Darwin ] || echo -ldl)
"$CC" -std=c89 -pedantic -Wall -Wextra -O2 -o "$SCRATCH/compare" "$ROOT/tests/mtlrender/compare.c"
if [ "$OS" = Darwin ]; then
	"$CC" -std=gnu89 -Wall -g -O2 $SANFLAGS $INC -o "$SCRATCH/pgsmetal" "$DIR/main.c" -framework Metal -framework Foundation -lobjc
else
	"$CC" -std=gnu99 -Wall -g -O2 $SANFLAGS "-I$ROOT/tests/mtlsim" -c -o "$SCRATCH/mtlsim.o" "$DIR/mtlsim.c"
	"$CC" -std=gnu89 -pedantic -Wall -Wno-long-long -g -O2 $SANFLAGS $INC "-I$ROOT/tests/mtlsim" -rdynamic -o "$SCRATCH/pgsmetal" \
		"$DIR/main.c" "$SCRATCH/mtlsim.o" -ldl -lm -lpthread
	# (Vulkan's frontend for the same core, which takes the runtime's symbols too)
	"$CC" -std=gnu99 -Wall -O2 $SANFLAGS $INC -isystem "$ROOT/3rdparty/vulkan-headers/include" -rdynamic -o "$SCRATCH/vknegotiate" \
		"$ROOT/tests/vknegotiate/main.c" "$SCRATCH/mtlsim.o" -ldl -lm -lpthread
fi

CASES=${PGSMETAL_CASES:-$(cut -d' ' -f1 "$GOLDEN")}
# (the first alone: it makes this machine's code of most of the shaders)
first=$(echo $CASES | cut -d' ' -f1)
sh "$DIR/build.sh" --one "$first"
if [ -f "$SCRATCH/no-device" ]; then
	echo "pgsmetal: skip: no Metal device"
	exit "${PGSMETAL_NO_DEVICE:-0}"
fi
for c in $CASES; do [ "$c" = "$first" ] || echo "$c"; done | xargs -P "${PGSMETAL_JOBS:-$(getconf _NPROCESSORS_ONLN)}" -I{} sh "$DIR/build.sh" --one {}

# How near a picture that is not the same has to be: bytes that are off by
# more, and how many may be
if [ "$OS" = Darwin ]; then
	NEAR=${PGSMETAL_NEAR:-2 5m}
else
	NEAR="1 0"
fi
failed=0
same=0
n=0
for c in $CASES; do
	n=$((n + 1))
	got=$(cat "$SCRATCH/$c.hash" 2> /dev/null || echo failed)
	near=$NEAR
	# The level of a mipmap is a logarithm, for which lavapipe has a line
	# between powers of two; gradients of every slope are where roundings
	# add up; and a depth buffer shown as a picture is off by a whole colour
	# where it is by the last bit of a float.
	[ "$OS" = Darwin ] || case "$c" in
		sw_mip_lod|step_gradients*) near="2 0" ;;
		step_depth) near="1 8000" ;;
	esac
	reference=$KEEP/$c.vulkan.ppm
	[ "$OS" != Darwin ] || reference=${PGSMETAL_REFERENCE:-$KEEP}/$c.vulkan.ppm
	case "$got" in
		failed*)
			echo "  FAIL: $c: the run failed ($got)"
			grep -v "$USUAL" "$SCRATCH/$c.log" | grep "FAIL\|mtlsim:\|Metal:\|Failed to\|rror" | sort | uniq -c | head -8 | cut -c1-400
			failed=$((failed + 1)) ;;
		"$(sed -n "s/^$c //p" "$GOLDEN")")
			same=$((same + 1)) ;;
		*)
			if [ ! -f "$reference" ]; then
				[ "$OS" = Darwin ] && echo "  $c: $got, and no picture to hold it to" ||
					{ echo "  FAIL: $c: $got, and Vulkan drew none"; failed=$((failed + 1)); }
			elif said=$("$SCRATCH/compare" "$KEEP/$c.metal.ppm" "$reference" $near); then
				echo "  $c: $said"
			else
				echo "  FAIL: $c: $said"
				failed=$((failed + 1))
			fi ;;
	esac
done
[ $failed = 0 ] || { echo "pgsmetal: FAIL: $failed of $n pictures"; exit 1; }
echo "pgsmetal: ok: $n pictures on Metal as on Vulkan, $same of them to the bit"

# The context taken away and given back, and run-ahead: the same picture
for way in PM_RESET_AT=20 PM_RUNAHEAD=1; do
	was=$(cat "$SCRATCH/$first.hash")
	env "$way" sh "$DIR/build.sh" --one "$first"
	if [ "$(cat "$SCRATCH/$first.hash")" != "$was" ]; then
		echo "pgsmetal: FAIL: $first with $way draws $(cat "$SCRATCH/$first.hash"), not $was"
		grep "FAIL\|mtlsim:\|Metal:\|Failed to" "$SCRATCH/$first.log" | head -5 | cut -c1-400
		exit 1
	fi
done
echo "pgsmetal: ok: after a context reset, and with run-ahead"
