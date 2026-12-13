#!/bin/sh
# SSE2 is the floor for the x86 EE recompiler: every SSSE3 or SSE4.1
# sequence it emits needs an SSE2 path picked at recompile time. This runs
# the EE recompiler and VIF kernel suites on an emulated CPU with nothing above SSE2
# (qemu-x86_64 -cpu qemu64,-pni), where each suite runs only its SSE2
# level (tests/eeisa.h) and an instruction above SSE2 faults rather than
# passing as it would on the host.
#
# Skipped without qemu-x86_64 or off x86-64.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)

echo "== EE recompiler on an SSE2-only CPU =="
case "$(uname -m 2>/dev/null)" in
  x86_64|amd64) ;;
  *) echo "  skipped: the emitted code is x86-64"; exit 0 ;;
esac
QEMU=${QEMU_X86_64:-qemu-x86_64}
if ! command -v "$QEMU" >/dev/null 2>&1; then
	echo "  skipped: no $QEMU (apt install qemu-user)"
	exit 0
fi

for s in eemuldiv eemmiword eemmihalf eepmfhl eemmiops eehilo eefpusse2 vifkernels mvuisa; do
	EERUN="$QEMU -cpu qemu64,-pni" sh "$ROOT/tests/$s/build.sh"
done
