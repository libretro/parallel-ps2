#!/bin/sh
# The paraLLEl-GS DXIL bank checked without a GPU (main.c says what).
# Runnable from any directory.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
GS=$ROOT/pcsx2/GS/parallel-gs/gs
LC=$ROOT/libretro/libretro-common
SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT
${CC:-cc} -O2 -std=c89 -pedantic -Wall -Wno-overlength-strings -I"$GS" -I"$LC/include" \
	"$ROOT/tests/pgs/pgs_dxil_variants.c" "$GS/pgs_prebuild.c" -o "$SCRATCH/variants"
${CC:-cc} -O1 -c -I"$LC/include" "$LC/encodings/encoding_rzstd.c" -o "$SCRATCH/rzstd.o"
${CC:-cc} -O1 -c -I"$LC/include" "$LC/encodings/encoding_xxh64.c" -o "$SCRATCH/xxh64.o"
${CC:-cc} -O1 -c -I"$LC/include" "$LC/utils/md5.c" -o "$SCRATCH/md5.o"
${CC:-cc} -O1 -std=c89 -pedantic -Wall -Wno-overlength-strings -I"$GS/shaders" -I"$LC/include" \
	"$DIR/main.c" "$GS/shaders/pgs_dxil_modules.c" "$SCRATCH/rzstd.o" "$SCRATCH/xxh64.o" \
	-I"$GS/../d3d12" "$GS/../d3d12/pgs_dxil_template.c" "$SCRATCH/md5.o" -o "$SCRATCH/check"
${CC:-cc} -O1 -std=c89 -pedantic -Wall "$ROOT/tests/pgs/pgs_bank_splice.c" -o "$SCRATCH/splice"
"$SCRATCH/splice" -x "$GS/shaders/slangmosh.c" "vram_copy_nobda_no16=$SCRATCH/copy.spv" > /dev/null
"$SCRATCH/variants" | "$SCRATCH/check" "$SCRATCH/copy.spv"
