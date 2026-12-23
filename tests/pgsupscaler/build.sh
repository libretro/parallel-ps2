#!/bin/sh
# paraLLEl-GS and a frontend's temporal upscaler: the matcher
# (pgs_upscaler.c) against scenes whose motion is known (main.c), the
# motion pass's shaders against their source, and the core on Vulkan with
# a stand-in for the frontend's upscaler (upscaler_host.h in
# tests/vknegotiate): a moving mesh drawn at 1x and at 2x, the jitter, the
# motion, the depth and the translucency it is told, that depth and
# picture have the same edges, the same with run-ahead, the LOD bias, and nothing from
# the validation layer if there is one. tests/pgsd3d12 has the same on
# D3D12. Without a core the first two only.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
GS=$ROOT/pcsx2/GS/parallel-gs/gs
SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT
CC=${CC:-cc}

$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 -c "$GS/pgs_upscaler.c" -I "$GS" -I "$ROOT/libretro/libretro-common/include" -o "$SCRATCH/upscaler.o"
SAN=
echo 'int main(void) { return 0; }' > "$SCRATCH/t.c"
$CC -fsanitize=address,undefined "$SCRATCH/t.c" -o "$SCRATCH/t" 2> /dev/null && "$SCRATCH/t" && SAN="-fsanitize=address,undefined"
$CC -std=gnu99 -Wall -Wno-format-security -O2 $SAN -I "$GS" -I "$ROOT/libretro/libretro-common/include" "$DIR/main.c" "$GS/pgs_upscaler.c" -lm -o "$SCRATCH/main"
"$SCRATCH/main"

# the shaders built again by the glslc they were built with
if command -v "${GLSLC:-glslc}" > /dev/null; then
	sh "$GS/shaders/upscaler_motion.sh" "$SCRATCH/motion.inc"
	if [ "$(sed -n 2p "$SCRATCH/motion.inc")" != "$(sed -n 2p "$GS/shaders/upscaler_motion.inc")" ]; then
		echo "pgsupscaler: shaders: skip: another glslc"
	elif ! cmp -s "$SCRATCH/motion.inc" "$GS/shaders/upscaler_motion.inc"; then
		echo "pgsupscaler: FAIL: upscaler_motion.inc is not its shaders' (run upscaler_motion.sh)"
		exit 1
	else
		echo "pgsupscaler: the shaders are their source's"
	fi
fi

case "$(uname -s)" in
	Linux) ;;
	*) echo "pgsupscaler: core: skip: not Linux"; exit 0 ;;
esac
CORE=${LRPS2_CORE:-$ROOT/pcsx2_libretro.so}
[ -f "$CORE" ] || { echo "pgsupscaler: core: skip: no core at $CORE"; exit 0; }
$CC -std=c89 -pedantic -Wall -Wno-long-long -O2 -I "$ROOT/libretro/libretro-common/include" \
	-o "$SCRATCH/swdraw" "$ROOT/tests/swdraw/main.c" -ldl -rdynamic
$CC -std=c99 -pedantic -Wall -O2 -I "$ROOT/libretro/libretro-common/include" \
	-isystem "$ROOT/3rdparty/vulkan-headers/include" -o "$SCRATCH/vknegotiate" "$ROOT/tests/vknegotiate/main.c" -ldl -rdynamic
SWDRAW_NTSC=1 "$SCRATCH/swdraw" --bios "$SCRATCH/case.bin" moving_mesh > /dev/null
LAYER=
for d in /usr/share/vulkan/explicit_layer.d /etc/vulkan/explicit_layer.d "${VK_LAYER_PATH:-/nonexistent}"; do
	[ -f "$d/VkLayer_khronos_validation.json" ] && LAYER='*validation*'
done
# run NAME WIDTH [VAR=value...]
run() {
	name=$1 width=$2
	shift 2
	mkdir -p "$SCRATCH/run"
	env VN_UPSCALER="$width" VN_UPSCALER_AT="$(sh "$DIR/check.sh" --at "$width")" VN_FRAMES=20 VN_IDLE_BIOS=1 \
		LRPS2_BIOS="$SCRATCH/case.bin" VN_RENDERER=paraLLEl-GS "$@" \
		timeout 600 "$SCRATCH/vknegotiate" "$CORE" "$SCRATCH/run" v2 > "$SCRATCH/$name.log" 2> "$SCRATCH/$name.err" || {
			tail -n 5 "$SCRATCH/$name.log" "$SCRATCH/$name.err"
			echo "pgsupscaler: FAIL: $name"
			exit 1
		}
}
if ! env VN_FRAMES=1 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/case.bin" VN_RENDERER=paraLLEl-GS "$SCRATCH/vknegotiate" "$CORE" \
		"$SCRATCH" v2 2>&1 | grep -q "presented"; then
	echo "pgsupscaler: core: skip: no Vulkan device it runs on"
	exit 0
fi
for width in 640 1280; do
	run "plain$width" "$width"
	sh "$DIR/check.sh" "$SCRATCH/plain$width.log" "$width" || { echo "pgsupscaler: FAIL: $width across"; exit 1; }
done
# an upscaler that takes nothing the renderer can draw: as without one
run none 100000
! grep -q "motion" "$SCRATCH/none.log" || { echo "pgsupscaler: FAIL: inputs for frames it does not take"; exit 1; }
# run-ahead: no reset from the states it loads, and the mesh still moves
run runahead 1280 VN_RUNAHEAD=1
grep "^  upscaler" "$SCRATCH/runahead.log" | sed -n '6,14p' | awk '
	/flags 2/ { ok++ } /edges 0,/ { edges++ } { split($0, p, /[()]/); split(p[4], m, " "); if (m[2] + 0 > 11) moved++ }
	END { if (ok != 9 || edges != 9 || moved < 3) { print "  FAIL: run-ahead: " ok + 0 " " edges + 0 " " moved + 0; exit 1 } }' ||
	{ echo "pgsupscaler: FAIL: run-ahead"; exit 1; }
# the LOD bias it asks for: a mipmapped texture's levels move with it, and
# stay with none
picture() {
	mkdir -p "$SCRATCH/run"
	env "$@" VN_HASH_IMAGE=1 VN_FRAMES=40 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/mip.bin" VN_RENDERER=paraLLEl-GS \
		timeout 600 "$SCRATCH/vknegotiate" "$CORE" "$SCRATCH/run" v2 2> /dev/null | sed -n 's/.*image:.*hash //p'
}
SWDRAW_NTSC=1 "$SCRATCH/swdraw" --bios "$SCRATCH/mip.bin" sw_mip_lod > /dev/null
without=$(picture VN_HASH_RGB=1)
level=$(picture VN_HASH_RGB=1 VN_UPSCALER=640 UH_MIP_BIAS=0)
sharper=$(picture VN_HASH_RGB=1 VN_UPSCALER=640 UH_MIP_BIAS=-3)
if [ -z "$without" ] || [ "$without" != "$level" ] || [ -z "$sharper" ] || [ "$sharper" = "$level" ]; then
	echo "pgsupscaler: FAIL: the LOD bias: $without without, $level with 0, $sharper with -3"
	exit 1
fi
# The rate frames are drawn at changes while they are: the upscaler turned
# on, and the option, from no cache. Nothing is built on the frame's
# threads for it: frames go on at the rate they have until it is ready.
changed() {
	name=$1
	shift
	rm -rf "$SCRATCH/cold"
	mkdir -p "$SCRATCH/cold"
	env "$@" VN_COUNT_PIPELINES=1 VN_HASH_LOG=1 VN_FRAMES=300 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/case.bin" \
		VN_RENDERER=paraLLEl-GS timeout 600 "$SCRATCH/vknegotiate" "$CORE" "$SCRATCH/cold" v2 > "$SCRATCH/$name.log" 2>&1 || {
			echo "pgsupscaler: FAIL: $name"
			exit 1
		}
	if ! grep -q "^  pipelines: 0 built on the frame's threads" "$SCRATCH/$name.log"; then
		grep "pipelines:" "$SCRATCH/$name.log"
		echo "pgsupscaler: FAIL: $name: pipelines built on the frame's threads"
		exit 1
	fi
	echo "pgsupscaler: $name: none built on the frame's threads"
}
changed "upscaler turned on" VN_UPSCALER=1280 VN_UPSCALER_AT="0,0" UH_FROM=30
changed "SSAA option changed" VN_OPTIONS_AT="30:pcsx2_pgs_ssaa=4x SSAA (ordered, can high-res)"
if [ -n "$LAYER" ]; then
	run validation 1280 VK_LOADER_LAYERS_ENABLE="$LAYER" VN_VERBOSE=1 \
		VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT
	if grep -q "Validation Error\|SYNC-HAZARD" "$SCRATCH/validation.log" "$SCRATCH/validation.err"; then
		grep -h "Validation Error\|SYNC-HAZARD" "$SCRATCH/validation.log" "$SCRATCH/validation.err" | cut -c1-300 | head -n 5
		echo "pgsupscaler: FAIL: the validation layer objects"
		exit 1
	fi
	echo "pgsupscaler: nothing from the validation layer"
fi
echo "pgsupscaler: ok"
