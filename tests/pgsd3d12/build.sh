#!/bin/sh
# paraLLEl-GS on D3D12 (main.c says how): every swdraw case drawn on a
# D3D12 frontend, against tests/pgsgolden's pictures, which Vulkan drew.
#
# Under Wine with vkd3d-proton, on whatever Vulkan device there is
# (lavapipe in CI). Needs, or it is skipped:
#   PGSD3D12_CORE  the core built for Windows (pcsx2_libretro.dll, by
#                  default this tree's)
#   PGSD3D12_VKD3D a folder with vkd3d-proton's d3d12.dll and d3d12core.dll
#   a MinGW-w64 gcc (MINGW_CC), and Wine (WINE, by default
#   /usr/lib/wine/wine64)
#
# PGSD3D12_CASES: some of the cases. PGSD3D12_OPTIONS: core options
# ("key=value;key=value") and PGSD3D12_GOLDEN the pictures they give.
# PGSD3D12_ENV: more of main.c's settings (PD_VERSION=1...). PGSD3D12_JOBS:
# cases at a time.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
WINE=${WINE:-/usr/lib/wine/wine64}
# what the core says of any run here: no BIOS settings yet, no fastmem under Wine
USUAL="fastmem area\|MEC file\|NVRAM"

if [ "${1:-}" = --one ]; then
	c=$2
	d=$SCRATCH/$c.run
	mkdir -p "$d"
	fr=$(SWDRAW_NTSC=1 "$SCRATCH/swdraw" --bios "$d/case.bin" "$c" | sed -n 's/^frames //p')
	[ -n "$fr" ] && [ "$fr" -gt 40 ] || fr=40
	# (a clean environment: Wine 9 falls over some of what CI's has)
	(cd "$SCRATCH" && env -i HOME="$HOME" PATH="$PATH" DISPLAY="$DISPLAY" WINEPREFIX="$WINEPREFIX" WINEDEBUG=-all \
		WINEDLLOVERRIDES="d3d12,d3d12core=n;mscoree,mshtml=" VKD3D_DEBUG=none VKD3D_SHADER_CACHE_PATH=0 \
		PD_FRAMES="$fr" PD_OPTIONS="$PGSD3D12_OPTIONS" $PGSD3D12_ENV \
		timeout 600 "$WINE" pgsd3d12.exe pcsx2_libretro.dll "$c.run" "$c.run/case.bin") > "$SCRATCH/$c.log" 2>&1 ||
		echo "exit $?" >> "$SCRATCH/$c.log"
	h=none
	# (a call refused, or a buffer asked for in two states, is said in the log)
	grep -q "^pgsd3d12: ok" "$SCRATCH/$c.log" && ! tr -d '\r' < "$SCRATCH/$c.log" | grep -v "$USUAL" | grep -q "^D3D12: \|Failed to" &&
		h=$(tr -d '\r' < "$SCRATCH/$c.log" | sed -n 's/.*image: \([0-9x]*\), hash \([0-9a-f]*\).*/\1:\2/p')
	echo "${h:-none}" > "$SCRATCH/$c.hash"
	rm -rf "$d"
	exit 0
fi

CORE=${PGSD3D12_CORE:-$ROOT/pcsx2_libretro.dll}
CC_WIN=${MINGW_CC:-x86_64-w64-mingw32-gcc}
GOLDEN=${PGSD3D12_GOLDEN:-$ROOT/tests/pgsgolden/golden.txt}
[ -f "$CORE" ] || { echo "pgsd3d12: skip: no core built for Windows (PGSD3D12_CORE)"; exit 0; }
[ -f "$PGSD3D12_VKD3D/d3d12core.dll" ] || { echo "pgsd3d12: skip: no vkd3d-proton (PGSD3D12_VKD3D)"; exit 0; }
[ -x "$WINE" ] && command -v "$CC_WIN" > /dev/null || { echo "pgsd3d12: skip: no Wine, or no MinGW-w64"; exit 0; }

SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT
PGSD3D12_OPTIONS=${PGSD3D12_OPTIONS:-}
PGSD3D12_ENV=${PGSD3D12_ENV:-}
WINEPREFIX=${WINEPREFIX:-$SCRATCH/prefix}
DISPLAY=${DISPLAY:-}
export SCRATCH WINE WINEPREFIX DISPLAY PGSD3D12_OPTIONS PGSD3D12_ENV
${CC:-cc} -std=c89 -pedantic -Wall -Wno-long-long -O2 -I "$ROOT/libretro/libretro-common/include" \
	-o "$SCRATCH/swdraw" "$ROOT/tests/swdraw/main.c" -ldl -rdynamic
"$CC_WIN" -std=gnu99 -Wall -O2 -D_WIN32_WINNT=0x0A00 -I "$ROOT/libretro/libretro-common/include" \
	-o "$SCRATCH/pgsd3d12.exe" "$DIR/main.c" -ld3d12
cp "$CORE" "$SCRATCH/pcsx2_libretro.dll"
cp "$PGSD3D12_VKD3D/d3d12.dll" "$PGSD3D12_VKD3D/d3d12core.dll" "$SCRATCH/"
for dll in libgcc_s_seh-1.dll libwinpthread-1.dll libstdc++-6.dll; do
	at=$("$CC_WIN" -print-file-name=$dll)
	[ -f "$at" ] && cp "$at" "$SCRATCH/"
done
[ -f "$WINEPREFIX/system.reg" ] || env -i HOME="$HOME" PATH="$PATH" DISPLAY="$DISPLAY" WINEPREFIX="$WINEPREFIX" \
	WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml=" "$WINE" wineboot -i > /dev/null 2>&1 || true

PGSD3D12_ENV="PD_FAILED_LOAD=1" sh "$DIR/build.sh" --one sw_clamp
grep -q "^pgsd3d12: failed load closed" "$SCRATCH/sw_clamp.log" ||
	{ echo "FAIL: context teardown after a failed load"; exit 1; }

CASES=${PGSD3D12_CASES:-$(cut -d' ' -f1 "$GOLDEN")}
for c in $CASES; do echo "$c"; done | xargs -P "${PGSD3D12_JOBS:-$(nproc)}" -I{} sh "$DIR/build.sh" --one {}

failed=0
n=0
for c in $CASES; do
	want=$(sed -n "s/^$c //p" "$GOLDEN")
	got=$(cat "$SCRATCH/$c.hash")
	n=$((n + 1))
	if [ "$got" != "$want" ]; then
		echo "  FAIL: $c on D3D12 draws $got, not $want"
		grep -v "$USUAL" "$SCRATCH/$c.log" | grep -i "fail\|D3D12:\|exit" | sort | uniq -c | head -5
		failed=$((failed + 1))
	fi
done
[ $failed = 0 ] || { echo "pgsd3d12: FAIL: $failed of $n pictures"; exit 1; }

# a frontend's temporal upscaler: a moving mesh at 1x and at 2x, and what
# comes with it (tests/pgsupscaler)
for width in ${PGSD3D12_UPSCALER:-640 1280}; do
	PGSD3D12_ENV="PD_UPSCALER=$width PD_UPSCALER_AT=$(sh "$ROOT/tests/pgsupscaler/check.sh" --at "$width")" \
		PGSD3D12_OPTIONS= sh "$DIR/build.sh" --one moving_mesh
	if [ "$(cat "$SCRATCH/moving_mesh.hash")" = none ] ||
			! sh "$ROOT/tests/pgsupscaler/check.sh" "$SCRATCH/moving_mesh.log" "$width"; then
		grep -v "$USUAL" "$SCRATCH/moving_mesh.log" | tail -n 5
		echo "pgsd3d12: FAIL: a temporal upscaler, $width across"
		exit 1
	fi
done
echo "pgsd3d12: ok: a temporal upscaler's motion, depth and jitter"
# the bank has the plain variants super-sampled: nothing here takes the
# dynamic ubershader (the core says so when it closes)
PGSD3D12_ENV="PD_VERBOSE=1" PGSD3D12_OPTIONS="pcsx2_pgs_ssaa=8x SSAA (can high-res)" sh "$DIR/build.sh" --one sw_clamp
if ! grep -q "^pgsd3d12: ok" "$SCRATCH/sw_clamp.log" || grep "drawn with the dynamic ubershader" "$SCRATCH/sw_clamp.log"; then
	echo "pgsd3d12: FAIL: plain draws at 8x SSAA without their own shaders"
	exit 1
fi
echo "pgsd3d12: ok: plain draws at 8x SSAA with shaders of their own"
echo "pgsd3d12: ok: $n pictures on D3D12 as on Vulkan"
