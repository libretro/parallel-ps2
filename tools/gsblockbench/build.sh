#!/bin/sh
# gs_block.h's palette expansions timed on the SSE4.1, AVX2 and AVX-512
# builds where the host runs them; the AVX2 build also times its own
# AVX-512-targeted expansion, which the core's AVX2 tier takes on an
# AVX-512 CPU, beside its AVX2 path. Usage:
#   sh tools/gsblockbench/build.sh
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include -I$ROOT/3rdparty/include -I$ROOT/libretro/libretro-common/include"
for tier in sse4.1 avx2 avx512; do
	case $tier in
		sse4.1) FLAGS="-msse4.1"; need=sse4_1 ;;
		avx2)   FLAGS="-mavx2 -mfma -mbmi -mbmi2"; need=avx2 ;;
		avx512) FLAGS="-mavx2 -mfma -mbmi -mbmi2 -mavx512f -mavx512bw -mavx512vl -mavx512dq -mavx512cd"; need=avx512bw ;;
	esac
	grep -qw $need /proc/cpuinfo || { echo "$tier: host lacks it"; continue; }
	"$CC" -std=gnu11 -O3 $FLAGS $INC -o "$TMP/bench" "$DIR/main.c"
	echo "$tier:"
	"$TMP/bench"
done
