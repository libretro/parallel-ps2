#!/bin/sh
# Makes the Metal renderer's functions and writes the bank the core is built
# with, so no build needs any of this:
#
#   tools/metal/gen_metal_shaders.sh
#
# into pcsx2/GS/Renderers/Metal/shaders/metal_bank.inc. The way there is
# GLSL (the OpenGL renderer's, as tools/metal/mtl_glsl.h gives it), SPIR-V
# (glslang, spirv-opt), AIR and a Metal library (tools/metal/gen_air.py):
# there is no Metal source, and no Mac is needed. glslangValidator and
# spirv-opt are the PATH's; OPT is LLVM 3.5's opt, which
# tools/metal/build_opt.sh builds if it is not given.
#
# Run after changing a .glsl of that renderer, the key (GSDynamicKey.h),
# the list of functions (GSMetalPrograms.h) or anything here, and commit the
# bank: tests/mtlprograms fails while it is not of the GLSL in the tree.
#
# KEEP=<dir> leaves what is made on the way there, to read.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
OUT="$ROOT/pcsx2/GS/Renderers/Metal/shaders/metal_bank.inc"
for t in glslangValidator spirv-opt python3; do
	command -v $t > /dev/null || { echo "gen_metal_shaders: no $t" >&2; exit 1; }
done
if [ -z "${OPT:-}" ]; then
	OPT=$(sh "$ROOT/tools/metal/build_opt.sh")
fi
export OPT
if [ -n "${KEEP:-}" ]; then
	TMP=$KEEP
	mkdir -p "$TMP"
else
	TMP=$(mktemp -d "${TMPDIR:-/tmp}/gen_metal_shaders.XXXXXX")
	trap 'rm -rf "$TMP"' EXIT
fi

LRC="$ROOT/libretro/libretro-common"
"${HOSTCC:-cc}" -std=gnu99 -O2 -w -I "$ROOT" -I "$ROOT/pcsx2" -I "$ROOT/common" -I "$LRC/include" \
	-o "$TMP/mtlshaders" "$ROOT/tools/metal/mtlshaders.c" \
	"$ROOT/pcsx2/GS/Renderers/Metal/GSMetalPrograms.c" "$ROOT/pcsx2/GS/Renderers/Deko3D/GSDekoPrograms.c" \
	"$LRC/encodings/encoding_rzstd.c" "$LRC/encodings/encoding_xxh64.c"

"$TMP/mtlshaders" list > "$TMP/list"
while read -r stage n; do
	"$TMP/mtlshaders" glsl "$n" > "$TMP/$n.$stage"
	# (one function, its values named rather than kept in variables: the
	# rest is LLVM's to do)
	if ! glslangValidator -V --target-env vulkan1.0 -o "$TMP/$n.glslang" "$TMP/$n.$stage" > "$TMP/$n.log" 2>&1 \
		|| ! spirv-opt --merge-return --inline-entry-points-exhaustive --eliminate-dead-functions \
			--eliminate-local-single-block --eliminate-local-single-store --ccp --eliminate-dead-branches \
			--merge-blocks --eliminate-dead-code-aggressive --remove-unused-interface-variables \
			"$TMP/$n.glslang" -o "$TMP/$n.spv" >> "$TMP/$n.log" 2>&1; then
		cat "$TMP/$n.log" >&2
		echo "gen_metal_shaders: function $n did not compile" >&2
		exit 1
	fi
done < "$TMP/list"

python3 -I "$ROOT/tools/metal/gen_air.py" "$TMP/list" "$TMP"
mkdir -p "$(dirname "$OUT")"
"$TMP/mtlshaders" bank "$TMP/ios.metallib" "$TMP/ios2.metallib" "$TMP/macos.metallib" "$TMP/macos2.metallib" > "$TMP/bank.inc"
cp "$TMP/bank.inc" "$OUT"
echo "wrote ${OUT#"$ROOT"/}: $(grep -c . "$TMP/list") functions;" \
	$(sed -n 's/^#define GS_MTL_BANK_\(TWO_\)*BYTES \([0-9]*\)u/\2/p' "$OUT") "bytes for iOS and for macOS," \
	$(sed -n 's/^#define GS_MTL_BANK_\(TWO_\)*PACKED_BYTES \([0-9]*\)u/\2/p' "$OUT") "compressed"
