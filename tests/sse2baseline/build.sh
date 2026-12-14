#!/bin/sh
# The core loads on any x86_64 CPU: SSE2 is the baseline, and code that
# gains from SSSE3, SSE4.1, AVX or AVX2 is built once per tier and picked
# from the CPU at run time. Two checks:
#
# slow.py compiles the shared sources that reach gs_vector.h for SSE2 and
# fails where one uses a helper SSE2 spells out as a loop or six or more
# instructions (a byte shuffle, a rounding multiply...): those belong in
# the tiers. It needs no build.
#
# scan.py disassembles every object of the built core outside the tiers
# and fails on any SSSE3, SSE4.x, AVX or wider instruction there (it says
# what is allowed and why). It takes the build directory (the repo root
# for the make build, the default; a CMake build tree) and skips without
# one.
#
# x86_64 only.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)

case "$(uname -m)" in
	x86_64|amd64) ;;
	*) echo "skip: x86_64 only"; exit 0 ;;
esac
command -v objdump >/dev/null || { echo "skip: no objdump"; exit 0; }
python3 -I "$DIR/slow.py" "$ROOT"
exec python3 -I "$DIR/scan.py" "${1:-$ROOT}"
