#!/bin/sh
# The core loads on any x86_64 CPU: SSE2 is the baseline, and code that
# gains from SSE4.1, AVX or AVX2 is built once per tier and picked from
# the CPU at run time. This disassembles every object of the built core
# outside the tiers and fails on any SSSE3, SSE4.x, AVX or wider
# instruction there (scan.py says what is allowed and why).
#
# x86_64 only; needs the built core's objects. Takes the build directory
# (the repo root for the make build, the default; a CMake build tree).
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)

case "$(uname -m)" in
	x86_64|amd64) ;;
	*) echo "skip: x86_64 only"; exit 0 ;;
esac
command -v objdump >/dev/null || { echo "skip: no objdump"; exit 0; }
exec python3 -I "$DIR/scan.py" "${1:-$ROOT}"
