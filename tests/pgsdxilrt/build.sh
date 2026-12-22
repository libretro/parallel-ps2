#!/bin/sh
# paraLLEl-GS's DXIL bank run on Vulkan (roundtrip.c says how): every
# swdraw case drawn with the pipelines the bank has made from its DXIL,
# turned back into SPIR-V by dxil-spirv, against tests/pgsgolden's
# pictures -- natively, then at 4x and 16x SSAA with super-sampled
# textures, where the dynamic ubershader and the super-sampled passes
# are drawn (their pictures written by a run without the bank first).
#
# Needs DXIL_SPIRV: a dxil-spirv tree built with CMake (its
# build/libdxil-spirv-c-shared.so and dxil_spirv_c.h); without it,
# skipped. PGSDXILRT_SSAA=0 runs the native pass only (CI: the
# super-sampled ones take three times as long). Runnable from any
# directory.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
GS=$ROOT/pcsx2/GS/parallel-gs/gs
LC=$ROOT/libretro/libretro-common
if [ -z "${DXIL_SPIRV:-}" ] || [ ! -f "$DXIL_SPIRV/build/libdxil-spirv-c-shared.so" ]; then
	echo "pgsdxilrt: skip: set DXIL_SPIRV to a built dxil-spirv tree"
	exit 0
fi
SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT
${CC:-cc} -O1 -fPIC -c -I"$LC/include" "$LC/encodings/encoding_rzstd.c" -o "$SCRATCH/rzstd.o"
${CC:-cc} -O1 -fPIC -c -I"$LC/include" "$LC/encodings/encoding_xxh64.c" -o "$SCRATCH/xxh64.o"
${CC:-cc} -O1 -fPIC -std=c99 -Wall -shared -I"$GS/shaders" -I"$LC/include" -I"$DXIL_SPIRV" \
	-isystem "$ROOT/3rdparty/vulkan-headers/include" \
	"$DIR/roundtrip.c" "$GS/shaders/pgs_dxil_bank.c" "$SCRATCH/rzstd.o" "$SCRATCH/xxh64.o" \
	-o "$SCRATCH/pgsdxilrt.so" -ldl -lpthread
export VN_DXIL_SPIRV_LIB="$DXIL_SPIRV/build/libdxil-spirv-c-shared.so"
HOOK="$SCRATCH/pgsdxilrt.so"
GOLDEN="$ROOT/tests/pgsgolden/golden.txt"
SAVED="$SCRATCH/golden.txt"
cp "$GOLDEN" "$SAVED"
trap 'cp "$SAVED" "$GOLDEN"; rm -rf "$SCRATCH"' EXIT
fail=0
# native: tests/pgsgolden's own pictures
VN_GIPA_HOOK="$HOOK" sh "$ROOT/tests/pgsgolden/build.sh" || fail=1
# super-sampled: pictures from a run without the bank, then with it
[ "${PGSDXILRT_SSAA:-1}" = 1 ] && SSAA_OPTS="pcsx2_pgs_ssaa=4x SSAA (sparse grid);pcsx2_pgs_ss_tex=enabled|pcsx2_pgs_ssaa=16x SSAA (ordered, can high-res 4x);pcsx2_pgs_ss_tex=enabled" || SSAA_OPTS=
IFS_SAVED=$IFS
IFS='|'
for opt in $SSAA_OPTS; do
	IFS=$IFS_SAVED
	export VN_OPTIONS="$opt"
	PGSGOLDEN_WRITE=1 sh "$ROOT/tests/pgsgolden/build.sh" > /dev/null
	echo "pgsdxilrt: $opt"
	VN_GIPA_HOOK="$HOOK" sh "$ROOT/tests/pgsgolden/build.sh" || fail=1
	cp "$SAVED" "$GOLDEN"
	IFS='|'
done
IFS=$IFS_SAVED
unset VN_OPTIONS
[ $fail = 0 ] || { echo "pgsdxilrt: FAIL: the DXIL bank does not draw what the SPIR-V does"; exit 1; }
echo "pgsdxilrt: ok: the DXIL bank draws every picture the SPIR-V does"
