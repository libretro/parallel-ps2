#!/bin/sh
# Compiles the deko3d renderer's programs and writes the bank the core is
# built with, so no build needs the compiler:
#
#   tools/deko3d/gen_deko3d_shaders.sh          the Switch's, with uam
#   tools/deko3d/gen_deko3d_shaders.sh drako3d  the Switch 2's, with uam2
#
# into pcsx2/GS/Renderers/Deko3D/shaders/<api>_bank.inc. The compiler is
# UAM if set, else $DEVKITPRO/tools/bin's, else the PATH's. uam comes with
# devkitPro's switch-tools; uam2 is https://github.com/ouncebrew/uam2.
#
# Both come from one GLSL, the OpenGL renderer's, as tools/deko3d/dk_glsl.h
# gives it to uam. Run after changing a .glsl of that renderer, the list of
# programs (GSDekoPrograms.h) or dk_glsl.h, and commit both banks:
# tests/dkprograms fails while they are not of the GLSL in the tree.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
API="${1:-deko3d}"
case "$API" in
	deko3d)  CC_NAME=uam;  CMD=tools/deko3d/gen_deko3d_shaders.sh ;;
	drako3d) CC_NAME=uam2; CMD="tools/deko3d/gen_deko3d_shaders.sh drako3d" ;;
	*) echo "usage: $0 [deko3d|drako3d]" >&2; exit 1 ;;
esac
if [ -z "${UAM:-}" ]; then
	UAM="${DEVKITPRO:-/opt/devkitpro}/tools/bin/$CC_NAME"
	[ -x "$UAM" ] || [ -x "$UAM.exe" ] || UAM=$(command -v "$CC_NAME" || true)
fi
if [ -z "$UAM" ]; then
	echo "gen_deko3d_shaders: no $CC_NAME (set UAM or DEVKITPRO)" >&2
	exit 1
fi
OUT="$ROOT/pcsx2/GS/Renderers/Deko3D/shaders/${API}_bank.inc"
TMP=$(mktemp -d "${TMPDIR:-/tmp}/gen_deko3d_shaders.XXXXXX")
trap 'rm -rf "$TMP"' EXIT

LRC="$ROOT/libretro/libretro-common"
"${HOSTCC:-cc}" -std=gnu99 -O2 -w -I "$ROOT" -I "$ROOT/pcsx2" -I "$ROOT/common" -I "$LRC/include" \
	-o "$TMP/dkshaders" "$ROOT/tools/deko3d/dkshaders.c" \
	"$ROOT/pcsx2/GS/Renderers/Deko3D/GSDekoPrograms.c" \
	"$LRC/encodings/encoding_rzstd.c" "$LRC/encodings/encoding_xxh64.c"

"$TMP/dkshaders" list > "$TMP/list"
while read -r stage n; do
	"$TMP/dkshaders" glsl "$n" > "$TMP/$n.glsl"
	if ! "$UAM" -s "$stage" -o "$TMP/$n.dksh" "$TMP/$n.glsl" > "$TMP/$n.log" 2>&1; then
		cat "$TMP/$n.log" >&2
		echo "gen_deko3d_shaders: program $n did not compile" >&2
		exit 1
	fi
	# A division uam makes of a float reciprocal can come out one short
	if grep -q "non-constant integer division" "$TMP/$n.log"; then
		echo "gen_deko3d_shaders: program $n divides an integer by a variable (dk_glsl.h)" >&2
		exit 1
	fi
done < "$TMP/list"

mkdir -p "$(dirname "$OUT")"
"$TMP/dkshaders" bank "$CMD" "$CC_NAME" "$TMP" > "$TMP/bank.inc"
mv "$TMP/bank.inc" "$OUT"
echo "wrote ${OUT#"$ROOT"/}: $(grep -c . "$TMP/list") programs, $(sed -n 's/^#define GS_DK_BANK_BYTES \([0-9]*\)u/\1/p' "$OUT") bytes, $(sed -n 's/^#define GS_DK_BANK_PACKED_BYTES \([0-9]*\)u/\1/p' "$OUT") compressed"
