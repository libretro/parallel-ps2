#!/bin/sh
# Writes the paraLLEl-GS DXIL bank (pcsx2/GS/parallel-gs/gs/shaders/
# pgs_dxil_bank.c and .h): every pipeline the D3D12 renderer builds, as
# DXIL made from the SPIR-V bank's own modules. There is no HLSL: the
# GLSL is built to SPIR-V as before (slangmosh.c, ubershader_dynamic.inc)
# and each module is converted, once per specialization the renderer
# builds, by Mesa's SPIR-V to DXIL compiler, then checked and signed by
# Microsoft's DXIL validator, so the D3D12 runtime takes it on any
# Windows without the shader hash bypass.
#
# Needs:
#   MESA_BUILD  a Mesa build tree with spirv-to-dxil (meson -Dspirv-to-dxil=true;
#               its compile_commands.json gives the flags pgs_dxil_conv builds with)
#   DXC         an unpacked DXC Linux release (bin/dxv, lib/libdxil.so)
#   zstd, glslangValidator
#
#   MESA_BUILD=/path/mesa/build DXC=/path/dxc ./dxilbank.sh [outdir]
#
# Run it again whenever a shader, slangmosh.c or ubershader_dynamic.inc
# changes. The list of what is built comes from pgs_dxil_variants.c,
# which follows pgs_renderer_build.c: change both together.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
GS=$ROOT/pcsx2/GS/parallel-gs/gs
OUT=${1:-$GS/shaders}
: "${MESA_BUILD:?set MESA_BUILD to a Mesa build tree}"
: "${DXC:?set DXC to an unpacked DXC release}"
MESA_SRC=$(CDPATH= cd -- "$MESA_BUILD/.." && pwd)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
JOBS=$(nproc 2>/dev/null || echo 2)

# --- the tools -------------------------------------------------------------
cc -O2 -std=c89 -pedantic -Wall -I"$GS" -I"$ROOT/libretro/libretro-common/include" \
	"$DIR/pgs_dxil_variants.c" "$GS/pgs_prebuild.c" -o "$WORK/pgs_dxil_variants"
cc -O2 -std=c89 -pedantic -Wall "$DIR/pgs_dxil_pack.c" -o "$WORK/pgs_dxil_pack"
cc -O2 -std=c89 -pedantic -Wall "$DIR/pgs_bank_splice.c" -o "$WORK/pgs_bank_splice"
# pgs_dxil_conv with the flags Mesa built its own spirv_to_dxil.c with
FLAGS=$(python3 - "$MESA_BUILD" <<'EOF'
import json, shlex, sys
build = sys.argv[1]
for e in json.load(open(build + '/compile_commands.json')):
    if e['file'].endswith('spirv_to_dxil/spirv_to_dxil.c'):
        a = shlex.split(e['command']); out = []; skip = False
        for x in a[1:]:
            if skip: skip = False; continue
            if x in ('-o', '-c', '-MF', '-MQ'): skip = True; continue
            if x.endswith('.c') or x.startswith('-MD'): continue
            if x.startswith('-I') and not x.startswith('-I/'): x = '-I' + build + '/' + x[2:]
            out.append(x)
        print(' '.join(out)); break
EOF
)
(cd "$MESA_BUILD" && cc $FLAGS -I"$MESA_SRC/src/compiler" -I"$GS/shaders" -w -c "$DIR/pgs_dxil_conv.c" -o "$WORK/conv.o")
B=$MESA_BUILD
c++ "$WORK/conv.o" -o "$WORK/pgs_dxil_conv" -Wl,--start-group \
	"$B/src/microsoft/spirv_to_dxil/libspirv_to_dxil.a" "$B/src/microsoft/compiler/libdxil_compiler.a" \
	"$B/src/compiler/nir/libnir.a" "$B/src/compiler/libcompiler.a" $(ls "$B"/src/compiler/spirv/*.a 2>/dev/null) \
	"$B/src/util/libmesa_util.a" "$B/src/util/libmesa_util_clflush.a" "$B/src/util/libmesa_util_clflushopt.a" \
	"$B/src/util/libmesa_util_simd.a" "$B/src/util/blake3/libblake3.a" "$B/src/c11/impl/libmesa_util_c11.a" \
	-Wl,--end-group -lz -lpthread -lm -lSPIRV-Tools-opt -lSPIRV-Tools

# --- the SPIR-V modules ----------------------------------------------------
"$WORK/pgs_dxil_variants" | awk '!seen[$0]++' > "$WORK/variants.txt"
mkdir -p "$WORK/spv"
set --
for name in $(awk '{ print $1 }' "$WORK/variants.txt" | sort -u | grep -v '^ubershader_dynamic\|^rr5_mirror\|^buffer_ops\|^quad_position\|^upscaler_'); do
	file=$(echo "$name" | tr -d ']' | tr '[' '_')
	set -- "$@" "$name=$WORK/spv/$file.spv"
done
"$WORK/pgs_bank_splice" -x "$GS/shaders/slangmosh.c" "$@" > /dev/null
set --
# the dynamic ubershader from ubershader_dynamic.inc, Ridge Racer V's mirror
# from the patch manager's, the upscaler's pass from upscaler_motion.inc
python3 - "$GS/shaders/ubershader_dynamic.inc" "$ROOT/patch_manager/ridge_racer_v/mirror/generated.h" "$WORK/spv" "$GS/shaders/upscaler_motion.inc" <<'DYN'
import re, struct, sys
for path, array, name in ((sys.argv[1], 'pgs_ubershader_dynamic', 'ubershader_dynamic'),
                          (sys.argv[1], 'pgs_ubershader_dynamic_no16', 'ubershader_dynamic_no16'),
                          (sys.argv[2], 'rr5_mirror_spirv', 'rr5_mirror'),
                          (sys.argv[4], 'pgs_upscaler_motion_vert', 'upscaler_motion_vert'),
                          (sys.argv[4], 'pgs_upscaler_depth_frag', 'upscaler_depth_frag'),
                          (sys.argv[4], 'pgs_upscaler_motion_frag', 'upscaler_motion_frag')):
    m = re.search(r'static const uint32_t %s\[\] =\s*\{(.*?)\};' % array, open(path).read(), re.S)
    w = [int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]+)u', m.group(1))]
    open('%s/%s.spv' % (sys.argv[3], name), 'wb').write(struct.pack('<%dI' % len(w), *w))
DYN
# the D3D12 renderer's own, which the Vulkan bank has not got: the quad with
# nothing but a position (pgs_dxil_conv.c; its generator word changed, so
# that the two modules hash apart), and the buffer operations
python3 - "$WORK/spv" <<'QUAD'
import sys
b = bytearray(open(sys.argv[1] + '/quad.spv', 'rb').read())
b[8] ^= 1
open(sys.argv[1] + '/quad_position.spv', 'wb').write(b)
QUAD
glslangValidator -V --target-env vulkan1.1 -o "$WORK/spv/buffer_ops.spv" "$GS/shaders/buffer_ops.comp" > /dev/null

# --- convert, check and sign each ------------------------------------------
mkdir -p "$WORK/dxil"
awk '{ print NR - 1 " " $0 }' "$WORK/variants.txt" > "$WORK/numbered.txt"
# one variant: its number, then the variants.txt line
cat > "$WORK/convert_one.sh" <<'ONE'
set -e
idx=$1 name=$2 stage=$3 wave=$4 sm=$5
shift 5
file=$(echo "$name" | tr -d ']' | tr '[' '_')
case $wave in
w64) waveargs="-w 64" ;;
w32) waveargs="-w 32" ;;
f32) waveargs="-w 32 -W" ;;
f64) waveargs="-w 64 -W" ;;
f8) waveargs="-w 8 -W" ;;
f16) waveargs="-w 16 -W" ;;
*) waveargs="" ;;
esac
rc=0
"$WORK/pgs_dxil_conv" $waveargs -m "$sm" "$WORK/spv/$file.spv" "$stage" "$WORK/dxil/$idx.raw" "$@" \
	2> "$WORK/dxil/$idx.log" || rc=$?
case $rc in
0) echo 0 > "$WORK/dxil/$idx.flag" ;;
3) echo 1 > "$WORK/dxil/$idx.flag" ;;
*) echo "conversion failed: $name $stage $wave $*" >&2; cat "$WORK/dxil/$idx.log" >&2; exit 255 ;;
esac
LD_LIBRARY_PATH="$DXC/lib" "$DXC/bin/dxv" "$WORK/dxil/$idx.raw" -o "$WORK/dxil/$idx.dxil" \
	> "$WORK/dxil/$idx.val" 2>&1 || true
grep -q "Validation succeeded" "$WORK/dxil/$idx.val" || {
	echo "validation failed: $name $stage $wave $*" >&2; cat "$WORK/dxil/$idx.val" >&2; exit 255; }
rm -f "$WORK/dxil/$idx.raw" "$WORK/dxil/$idx.log" "$WORK/dxil/$idx.val"
ONE
export WORK DXC
xargs -P "$JOBS" -L 1 sh "$WORK/convert_one.sh" < "$WORK/numbered.txt"

# --- pack ------------------------------------------------------------------
: > "$WORK/blobs.bin"
: > "$WORK/sizes.txt"
: > "$WORK/flags.txt"
i=0
n=$(wc -l < "$WORK/variants.txt")
while [ "$i" -lt "$n" ]; do
	cat "$WORK/dxil/$i.dxil" >> "$WORK/blobs.bin"
	wc -c < "$WORK/dxil/$i.dxil" >> "$WORK/sizes.txt"
	cat "$WORK/dxil/$i.flag" >> "$WORK/flags.txt"
	i=$((i + 1))
done
zstd -q -19 --long=27 -f "$WORK/blobs.bin" -o "$WORK/blobs.bin.zst"
# each SPIR-V module's FNV-1a 64 hash, what a renderer's module is known by
python3 - "$WORK/spv" > "$WORK/hashes.txt" <<'HASH'
import os, sys
for f in sorted(os.listdir(sys.argv[1])):
    h = 0xcbf29ce484222325
    for b in open(os.path.join(sys.argv[1], f), 'rb').read():
        h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
    stem = f[:-4]
    # the bank's name back from the file's: upload_1 is upload[1],
    # ubershader_no16_0_0 is ubershader_no16[0][0]
    parts = stem.split('_')
    idx = []
    while parts and parts[-1].isdigit():
        idx.insert(0, parts.pop())
    print('%s%s %016x' % ('_'.join(parts), ''.join('[%s]' % i for i in idx), h))
HASH
"$WORK/pgs_dxil_pack" "$WORK/variants.txt" "$WORK/sizes.txt" "$WORK/flags.txt" "$WORK/hashes.txt" "$WORK/blobs.bin.zst" \
	"$(wc -c < "$WORK/blobs.bin")" "$OUT/pgs_dxil_bank.c" "$OUT/pgs_dxil_bank.h"
# which compiler and validator made it
MESA_REV=$(git -C "$MESA_SRC" rev-parse HEAD 2>/dev/null || echo unknown)
DXV_VER=$(LD_LIBRARY_PATH="$DXC/lib" "$DXC/bin/dxc" --version 2>/dev/null | head -n 1 || echo unknown)
for f in "$OUT/pgs_dxil_bank.c" "$OUT/pgs_dxil_bank.h"; do
	sed -i "1a /* Mesa spirv_to_dxil $MESA_REV; validated and signed by $DXV_VER */" "$f"
done
