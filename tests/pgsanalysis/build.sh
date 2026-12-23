#!/bin/sh
# paraLLEl-GS's texture analysis (gs/shaders/sampler_feedback.comp): of a
# texture used for one pass only the blocks its primitives sample are
# uploaded, once for each sample with super-sampled textures. It writes
# through buffer device addresses; a device without them (D3D12 has none)
# has a build with offsets in two buffers instead, and did without once: a
# 9 times larger upload in moving_mesh.
#
#  - sampler_feedback_nobda.inc is what its source builds to (glslc; the
#    version that made it, else skipped).
#  - Each case drawn with addresses and without is the same picture, for
#    no more workgroups (a hundredth over).
#
# Runs the built core on lavapipe: LRPS2_CORE, by default this tree's.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
SHADERS=$ROOT/pcsx2/GS/parallel-gs/gs/shaders
SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT
CC=${CC:-cc}

if command -v "${GLSLC:-glslc}" > /dev/null 2>&1 &&
		grep -qF "glslc: $("${GLSLC:-glslc}" --version | head -n 1) " "$SHADERS/sampler_feedback_nobda.inc"; then
	sh "$SHADERS/sampler_feedback_nobda.sh" "$SCRATCH/analysis.inc"
	cmp "$SCRATCH/analysis.inc" "$SHADERS/sampler_feedback_nobda.inc" || {
		echo "pgsanalysis: FAIL: sampler_feedback_nobda.inc is not its shader's (run sampler_feedback_nobda.sh)"
		exit 1
	}
	echo "pgsanalysis: the shader is its source's"
else
	echo "pgsanalysis: skip: the shader's source: another glslc"
fi

case "$(uname -s)" in
	Linux) ;;
	*) echo "pgsanalysis: core: skip: not Linux"; exit 0 ;;
esac
CORE=${LRPS2_CORE:-$ROOT/pcsx2_libretro.so}
[ -f "$CORE" ] || { echo "pgsanalysis: core: skip: no core at $CORE"; exit 0; }
$CC -std=c89 -pedantic -Wall -Wno-long-long -O2 -I "$ROOT/libretro/libretro-common/include" \
	-o "$SCRATCH/swdraw" "$ROOT/tests/swdraw/main.c" -ldl -rdynamic
$CC -std=c99 -pedantic -Wall -O2 -I "$ROOT/libretro/libretro-common/include" \
	-isystem "$ROOT/3rdparty/vulkan-headers/include" -o "$SCRATCH/vknegotiate" "$ROOT/tests/vknegotiate/main.c" -ldl -rdynamic

# draw NAME [VAR=value...]: the picture's hash and the workgroups it took
draw() {
	name=$1
	shift
	mkdir "$SCRATCH/$name"
	env "$@" VN_COUNT_CALLS=1 VN_HASH_RGB=1 VN_HASH_IMAGE=1 VN_FRAMES=60 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/case.bin" \
		VN_OPTIONS="pcsx2_pgs_ssaa=8x SSAA (can high-res);pcsx2_pgs_ss_tex=enabled" VN_RENDERER=paraLLEl-GS \
		timeout 600 "$SCRATCH/vknegotiate" "$CORE" "$SCRATCH/$name" v2 2> /dev/null > "$SCRATCH/$name.log" || true
	sed -n 's/.*image:.*hash //p' "$SCRATCH/$name.log"
	tr ' ' '\n' < "$SCRATCH/$name.log" | sed -n 's/^groups=//p' | awk '{ n += $1 } END { print n + 0 }'
}
for c in ${PGSANALYSIS_CASES:-moving_mesh texture_wide_stride stream_target_corners}; do
	SWDRAW_NTSC=1 "$SCRATCH/swdraw" --bios "$SCRATCH/case.bin" "$c" > /dev/null
	set -- $(draw "$c.with") $(draw "$c.without" VN_VULKAN_1_1=1 VN_HIDE_EXT=VK_KHR_buffer_device_address)
	if [ $# != 4 ]; then
		echo "pgsanalysis: skip: $c: no picture (no Vulkan device?)"
		exit 0
	fi
	if [ "$1" != "$3" ] || [ "$2" = 0 ] || [ "$4" -gt $(($2 + $2 / 100 + 1)) ]; then
		echo "pgsanalysis: FAIL: $c: $1 in $2 workgroups with addresses, $3 in $4 without"
		exit 1
	fi
	echo "  $c: the same picture, $2 workgroups with addresses, $4 without"
done
echo "pgsanalysis: ok"
