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
${CC:-cc} -O1 -std=c89 -pedantic -Wall -Wno-overlength-strings -I"$GS/shaders" -I"$LC/include" \
	"$DIR/main.c" "$GS/shaders/pgs_dxil_bank.c" "$SCRATCH/rzstd.o" "$SCRATCH/xxh64.o" -o "$SCRATCH/check"
"$SCRATCH/variants" | "$SCRATCH/check"
