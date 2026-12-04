#!/bin/sh
# Switch2Jit with the arm64 emitter's two views of code (main.c). Builds
# for AArch64 with $CC (or aarch64-linux-gnu-gcc when that is there) and
# runs it under qemu-user off AArch64; skips without either.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
XCC=${CC:-cc}
case "$("$XCC" -dumpmachine 2>/dev/null)" in
	aarch64*linux*) ;;
	*) XCC=aarch64-linux-gnu-gcc ;;
esac
if ! command -v "$XCC" >/dev/null 2>&1; then
	echo "switch2split: skipped (no AArch64 compiler)"
	exit 0
fi
RUN=
if [ "$(uname -m 2>/dev/null)" != aarch64 ]; then
	command -v "${QEMU:-qemu-aarch64}" >/dev/null 2>&1 || { echo "switch2split: skipped (no qemu-aarch64)"; exit 0; }
	RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu"
fi
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include -I$ROOT/libretro/libretro-common/include -I$ROOT/3rdparty -I$ROOT/3rdparty/include -I$ROOT/tests/switch2shape/sdk"
FLAGS="-std=gnu89 -O1 -g -D__SWITCH2__ -DNDEBUG -Werror=implicit-function-declaration -Werror=declaration-after-statement"
for src in "$DIR/main.c" "$ROOT/pcsx2/arm64/Switch2Jit.c" "$ROOT/pcsx2/arm64/AsmHelpers.c" "$ROOT/pcsx2/arm64/a64emit.c" \
	"$ROOT/libretro/libretro-common/memmap/memmap.c" "$ROOT/libretro/libretro-common/memmap/memalign.c"; do
	"$XCC" $FLAGS $INC -c "$src" -o "$TMP/$(basename "$src" .c).o"
done
"$XCC" -o "$TMP/switch2split" "$TMP"/*.o
env -u TMPDIR $RUN "$TMP/switch2split"
