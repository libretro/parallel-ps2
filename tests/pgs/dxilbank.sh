#!/bin/sh
# Writes the paraLLEl-GS DXIL bank (pcsx2/GS/parallel-gs/gs/shaders/
# pgs_dxil_modules.c and .h): every pipeline the D3D12 renderer builds, as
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
#   MESA_BUILD=/path/mesa/build DXC=/path/dxc ./dxilbank.sh --analysis [outdir]
#   MESA_BUILD=/path/mesa/build DXC=/path/dxc ./dxilbank.sh --templates [outdir]
#   MESA_BUILD=/path/mesa/build DXC=/path/dxc ./dxilbank.sh --copy-no16 [outdir]
#   MESA_BUILD=/path/mesa/build DXC=/path/dxc ./dxilbank.sh --gpu24 [outdir]
#
# --copy-no16 writes pgs_dxil_copy_no16.inc alone: the VRAM copy without
# 16-bit operations, which the renderer takes before the bank's while it
# knows it by the SPIR-V's hash, so that a change to that shader need not
# regenerate the bank. (A full run puts it in the bank too.)
#
# Mesa must have pgs_dxil_patchable.patch (beside this script) applied:
# pgs_dxil_conv builds against it.
#
# --templates writes pgs_dxil_templates.inc alone: the dynamic ubershader
# with its five variant words as constants the renderer writes, which it
# makes every variant the bank has not got from, as Vulkan's
# specialisation constants do.
#
# --gpu24 writes pgs_dxil_gpu24.inc alone: the circuit in PS1 mode's movie
# format (sample_circuit_gpu24.frag), one module with no constants, which
# is not in the bank either. Run it after a change to that shader.
#
# --analysis writes pgs_dxil_analysis.inc alone, the texture analysis'
# two modules (sampler_feedback_nobda.inc), which are not in the bank.
#
# Run it again whenever a shader, slangmosh.c or ubershader_dynamic.inc
# changes. The list of what is built comes from pgs_dxil_variants.c,
# which follows pgs_renderer_build.c: change both together.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
GS=$ROOT/pcsx2/GS/parallel-gs/gs
ANALYSIS=
TEMPLATES=
COPY_NO16=
GPU24=
if [ "${1:-}" = --gpu24 ]; then
	GPU24=1
	shift
elif [ "${1:-}" = --analysis ]; then
	ANALYSIS=1
	shift
elif [ "${1:-}" = --templates ]; then
	TEMPLATES=1
	shift
elif [ "${1:-}" = --copy-no16 ]; then
	COPY_NO16=1
	shift
fi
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

templates() {
	"$WORK/pgs_dxil_variants" | awk '!seen[$0]++' | grep '^ubershader_dynamic' > "$WORK/templates.txt"
	python3 "$DIR/pgs_dxil_templates.py" "$GS/shaders/ubershader_dynamic.inc" "$WORK" "$DXC" "$JOBS" \
		"$OUT/pgs_dxil_templates.inc"
}

# --- the texture analysis, by itself ---------------------------------------
if [ -n "$ANALYSIS" ]; then
	{
		echo "/* Generated by tests/pgs/dxilbank.sh --analysis: do not edit. The texture"
		echo " * analysis as DXIL, and what its SPIR-V hashes to (as the bank's do). */"
	} > "$WORK/analysis.inc"
	for v in pgs_sampler_feedback_nobda:6.2 pgs_sampler_feedback_nobda_no16:6.0; do
		name=${v%:*}
		python3 - "$GS/shaders/sampler_feedback_nobda.inc" "$name" "$WORK/$name.spv" <<'SPV'
import re, struct, sys
m = re.search(r'static const uint32_t %s\[\] =\s*\{(.*?)\};' % sys.argv[2], open(sys.argv[1]).read(), re.S)
w = [int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]+)u', m.group(1))]
open(sys.argv[3], 'wb').write(struct.pack('<%dI' % len(w), *w))
SPV
		"$WORK/pgs_dxil_conv" -m "${v#*:}" "$WORK/$name.spv" c "$WORK/$name.raw" || [ $? = 3 ]
		LD_LIBRARY_PATH="$DXC/lib" "$DXC/bin/dxv" "$WORK/$name.raw" -o "$WORK/$name.dxil" > "$WORK/val" 2>&1 || true
		grep -q "Validation succeeded" "$WORK/val" || { cat "$WORK/val" >&2; exit 1; }
		python3 - "$WORK/$name" "$name" >> "$WORK/analysis.inc" <<'INC'
import struct, sys
h = 0xcbf29ce484222325
for b in open(sys.argv[1] + '.spv', 'rb').read():
    h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
d = open(sys.argv[1] + '.dxil', 'rb').read()
n = sys.argv[2].replace('pgs_', 'pgs_dxil_', 1)
print('static const uint32_t %s_hash[2] = { 0x%08x, 0x%08x };' % (n, h >> 32, h & 0xffffffff))
print('#define %s_SIZE %u' % (n.upper(), len(d)))
print('static const uint32_t %s[] =\n{' % n)
d += b'\0' * (-len(d) % 4)
w = struct.unpack('<%dI' % (len(d) // 4), d)
for i in range(0, len(w), 10):
    print('\t' + ''.join('0x%x,' % x for x in w[i:i + 10]))
print('};')
INC
	done
	cp "$WORK/analysis.inc" "$OUT/pgs_dxil_analysis.inc"
	exit 0
fi

# --- PS1 mode's 24-bit circuit, by itself -----------------------------------
if [ -n "$GPU24" ]; then
	name=sample_circuit_gpu24
	"$WORK/pgs_bank_splice" -x "$GS/shaders/slangmosh.c" "$name=$WORK/$name.spv" > /dev/null
	"$WORK/pgs_dxil_conv" -m 6.0 "$WORK/$name.spv" f "$WORK/$name.raw" || [ $? = 3 ]
	LD_LIBRARY_PATH="$DXC/lib" "$DXC/bin/dxv" "$WORK/$name.raw" -o "$WORK/$name.dxil" > "$WORK/val" 2>&1 || true
	grep -q "Validation succeeded" "$WORK/val" || { cat "$WORK/val" >&2; exit 1; }
	python3 - "$WORK/$name" > "$WORK/gpu24.inc" <<'INC'
import struct, sys
h = 0xcbf29ce484222325
for b in open(sys.argv[1] + '.spv', 'rb').read():
    h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
d = open(sys.argv[1] + '.dxil', 'rb').read()
print('/* Generated by tests/pgs/dxilbank.sh --gpu24: do not edit. The circuit in')
print(' * PSGPU24 (sample_circuit_gpu24.frag) as DXIL, and what its SPIR-V hashes')
print(' * to (as the bank\'s do). */')
print('static const uint32_t pgs_dxil_gpu24_hash[2] = { 0x%08x, 0x%08x };' % (h >> 32, h & 0xffffffff))
print('#define PGS_DXIL_GPU24_SIZE %u' % len(d))
print('static const uint32_t pgs_dxil_gpu24[] =\n{')
d += b'\0' * (-len(d) % 4)
w = struct.unpack('<%dI' % (len(d) // 4), d)
for i in range(0, len(w), 10):
    print('\t' + ''.join('0x%x,' % x for x in w[i:i + 10]))
print('};')
INC
	cp "$WORK/gpu24.inc" "$OUT/pgs_dxil_gpu24.inc"
	exit 0
fi

# --- the variant templates, by themselves -----------------------------------
if [ -n "$TEMPLATES" ]; then
	templates
	exit 0
fi

# --- the SPIR-V modules ----------------------------------------------------
"$WORK/pgs_dxil_variants" | awk '!seen[$0]++' > "$WORK/variants.txt"
if [ -n "$COPY_NO16" ]; then
	grep '^vram_copy_nobda_no16 ' "$WORK/variants.txt" > "$WORK/copy.txt"
	mv "$WORK/copy.txt" "$WORK/variants.txt"
fi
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
[ -n "$COPY_NO16" ] || python3 - "$WORK/spv" <<'QUAD'
import sys
b = bytearray(open(sys.argv[1] + '/quad.spv', 'rb').read())
b[8] ^= 1
open(sys.argv[1] + '/quad_position.spv', 'wb').write(b)
QUAD
glslangValidator -V --target-env vulkan1.1 -o "$WORK/spv/buffer_ops.spv" "$GS/shaders/buffer_ops.comp" > /dev/null

# --- convert, check and sign each ------------------------------------------
mkdir -p "$WORK/dxil"
# (the shading variants are the templates': their module is only named in the
# bank, with the hash of its SPIR-V, and none is converted)
awk '!/^ubershader(_no16)?\[/ { print NR - 1 " " $0 }' "$WORK/variants.txt" > "$WORK/numbered.txt"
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

if [ -n "$COPY_NO16" ]; then
	python3 "$DIR/pgs_dxil_copy.py" "$WORK" "$OUT/pgs_dxil_copy_no16.inc"
	exit 0
fi

# --- pack ------------------------------------------------------------------
: > "$WORK/blobs.bin"
: > "$WORK/sizes.txt"
: > "$WORK/flags.txt"
i=0
n=$(wc -l < "$WORK/variants.txt")
while [ "$i" -lt "$n" ]; do
	if [ -f "$WORK/dxil/$i.dxil" ]; then
		cat "$WORK/dxil/$i.dxil" >> "$WORK/blobs.bin"
		wc -c < "$WORK/dxil/$i.dxil" >> "$WORK/sizes.txt"
		cat "$WORK/dxil/$i.flag" >> "$WORK/flags.txt"
	else
		echo 0 >> "$WORK/sizes.txt"
		echo 0 >> "$WORK/flags.txt"
	fi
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
	"$(wc -c < "$WORK/blobs.bin")" "$OUT/pgs_dxil_modules.c" "$OUT/pgs_dxil_bank.h"
# which compiler and validator made it
MESA_REV=$(git -C "$MESA_SRC" rev-parse HEAD 2>/dev/null || echo unknown)
DXV_VER=$(LD_LIBRARY_PATH="$DXC/lib" "$DXC/bin/dxc" --version 2>/dev/null | head -n 1 || echo unknown)
for f in "$OUT/pgs_dxil_modules.c" "$OUT/pgs_dxil_bank.h"; do
	sed -i "1a /* Mesa spirv_to_dxil $MESA_REV; validated and signed by $DXV_VER */" "$f"
done
# and the variant templates, made from the same dynamic ubershader
templates
# and the VRAM copy's own file, so that it is never of an older shader
sh "$DIR/dxilbank.sh" --copy-no16 "$OUT"
