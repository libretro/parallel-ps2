#!/bin/sh
# The multi-ISA tiers draw alike. The GS/IPU sources are built once per
# tier (sse2, sse4, avx, avx2, the last with AVX-512 reads where the CPU
# has it) and the core picks one from the CPU's
# features at startup; this relinks the built core with a cpu_features_get
# that can hide features (mask.c), then runs tests/swdraw once per tier the
# host can execute and requires each to pass against the golden and to
# draw what the newest tier draws. The sse2 run also puts the EE and VU
# recompilers on their SSE2 paths.
#
# x86_64 Linux only; needs the built core's objects (make first).
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)

case "$(uname -s)-$(uname -m)" in
	Linux-x86_64) ;;
	*) echo "skip: x86_64 Linux only"; exit 0 ;;
esac
FEAT="$ROOT/libretro/libretro-common/features/features_cpu.o"
if [ ! -f "$ROOT/pcsx2_libretro.so" ] || [ ! -f "$FEAT" ]; then
	echo "skip: no built core (make first)"
	exit 0
fi

SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT

# The core's own link line, with the renamed probe and the mask beside it.
LINK=$(cd "$ROOT" && make -n -B 2>/dev/null | grep -- '-opcsx2_libretro.so ' | tail -n 1)
[ -n "$LINK" ] || { echo "FAIL: could not find the core's link line"; exit 1; }
objcopy --redefine-sym cpu_features_get=cpu_features_get_host "$FEAT" "$SCRATCH/features_cpu.o"
${CC:-cc} -O2 -fPIC -c "$DIR/mask.c" -o "$SCRATCH/mask.o"
LINK=$(printf '%s\n' "$LINK" | sed \
	-e "s# libretro/libretro-common/features/features_cpu.o # $SCRATCH/features_cpu.o $SCRATCH/mask.o #" \
	-e "s#-opcsx2_libretro.so #-o$SCRATCH/core.so #")
(cd "$ROOT" && sh -c "$LINK")
echo "linked: test core"

# Bits each tier hides (libretro.h RETRO_SIMD_*): SSSE3 7, SSE4 10,
# SSE42 11, AVX 4, AVX2 12, AVX512 22, FMA3 29.
hide() { printf '0x%x' $(( ~($1) & 0xffffffff )); }
SSE2=$(hide '(1<<7)|(1<<10)|(1<<11)|(1<<4)|(1<<12)|(1<<22)|(1<<29)')
SSE4=$(hide '(1<<4)|(1<<12)|(1<<22)|(1<<29)')
AVX=$(hide '(1<<12)|(1<<22)|(1<<29)')
AVX2=$(hide '(1<<22)')

failed=0
ref=""
# (the avx2 tier twice: on an AVX-512 CPU it takes the AVX-512 4-bit
# texture reads, gs_block.h's GS_BLOCK_AVX512_FN, and without one its own)
for t in "avx512 0xffffffff" "avx2 $AVX2" "avx $AVX" "sse4 $SSE4" "sse2 $SSE2"; do
	set -- $t
	case $1 in
		avx512) grep -qw avx512bw /proc/cpuinfo || { echo "skip: avx2 tier with AVX-512 reads, host lacks AVX-512"; continue; } ;;
		avx2) grep -qw avx2 /proc/cpuinfo || { echo "skip: avx2 tier, host lacks it"; continue; } ;;
		avx)  grep -qw avx /proc/cpuinfo || { echo "skip: avx tier, host lacks it"; continue; } ;;
		sse4) grep -qw sse4_1 /proc/cpuinfo || { echo "skip: sse4 tier, host lacks it"; continue; } ;;
	esac
	echo "=== tier $1"
	if ! LRPS2_TEST_SIMD_MASK=$2 LRPS2_CORE="$SCRATCH/core.so" sh "$ROOT/tests/swdraw/build.sh" > "$SCRATCH/$1.log" 2>&1; then
		grep FAIL "$SCRATCH/$1.log" | head -20
		echo "FAIL: tier $1 fails swdraw"
		failed=1
		continue
	fi
	grep ' ok,' "$SCRATCH/$1.log" | sort > "$SCRATCH/$1.pics"
	echo "$(wc -l < "$SCRATCH/$1.pics") cases ok"
	if [ -z "$ref" ]; then
		ref=$1
	elif ! cmp -s "$SCRATCH/$ref.pics" "$SCRATCH/$1.pics"; then
		diff "$SCRATCH/$ref.pics" "$SCRATCH/$1.pics" | head -20
		echo "FAIL: tier $1 draws differently from tier $ref"
		failed=1
	fi
done
[ $failed = 0 ] && echo "PASS: every tier draws alike"
exit $failed
