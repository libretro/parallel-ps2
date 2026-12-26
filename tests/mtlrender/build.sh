#!/bin/sh
# The Metal renderer drawing.
#
# On Linux no Mac is needed: ../mtlsim is a Metal, and an Objective-C
# runtime, that runs the AIR the core carries in software and holds the
# renderer to Metal's rules (what a pass, a pipeline state and a draw have
# to agree on, who owns an object and for how long, nothing written while
# the GPU may read it, nothing drawn into the texture the frontend has).
# ../glnegotiate's frontend is built onto it (GN_METAL). Each of
# tests/swdraw's cases below boots, and its picture is held to the OpenGL
# renderer's with its dynamic programs, which are the same GLSL. No
# pipeline state may be made at a draw, and nothing allocated during play.
# Then a few on the other GPUs the renderer knows, and with the pipelines
# and the rings it falls back on. What this cannot show is whether Apple's
# Metal takes that AIR, and what its GPUs draw.
#
# On a Mac the same runs on its own Metal, and the pictures are held to
# those of the OpenGL renderer that a run on Linux left (MTLRENDER_KEEP
# there, MTLRENDER_REFERENCE here), of which a GPU may round a few bytes
# in a thousand otherwise; without them the pictures drawn in the ways the
# renderer has are held to each other.
#
# Runs a core built with HAVE_METAL=1, which it makes in a copy of the
# tree (MTLRENDER_DIR, kept there if it is given), or LRPS2_METAL_CORE: on
# a Mac made as it is, on Linux with
#   make HAVE_METAL=1 METAL_INCDIR=tests/mtlsim METAL_LIBS=-Wl,-z,undefs
# (the harness has the runtime's symbols). A core is a long build: without
# GN_REQUIRE_GL, MTLRENDER_DIR or a core the harness is compiled and the
# run skipped, as it is without an OpenGL 4.5 context, or a Metal device.
#
# MTLRENDER_CASES names the cases to run, "all" for all of tests/swdraw's
# that show a picture. MTLRENDER_KEEP keeps the pictures, and in
# refused.txt there what Metal said of a library, a pipeline state or a
# command buffer it would not have. SANFLAGS builds
# the harness and the core with it. MTLRENDER_WAYS=0 leaves out the other
# ways, 2 draws every case in each.
#
# Linux needs an LLVM that reads AIR (llvm-dis) and its clang: LLVM_DIS and
# CLANG name them.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
LRC="$ROOT/libretro/libretro-common"
METAL="$ROOT/pcsx2/GS/Renderers/Metal"
CC=${CC:-cc}
CLANG=${CLANG:-clang}
LLVM_DIS=${LLVM_DIS:-llvm-dis}
export LLVM_DIS
JOBS=${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}
OS=$(uname -s)
case "$OS-$(uname -m)" in
	Darwin-*) ;;
	Linux-x86_64)
		for t in "$CLANG" "$LLVM_DIS" python3; do
			command -v "$t" > /dev/null || { echo "mtlrender: skipped (no $t)"; exit 0; }
		done ;;
	*) echo "mtlrender: skipped (a Mac, or x86-64 Linux)"; exit 0 ;;
esac

WORK=$(mktemp -d "${TMPDIR:-/tmp}/mtlrender.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
KEEP=${MTLRENDER_KEEP:-$WORK/pictures}
mkdir -p "$KEEP"
"$CC" -std=c89 -pedantic -Wall -Wno-long-long -O2 -I"$LRC/include" -o "$WORK/swdraw" "$ROOT/tests/swdraw/main.c" $([ "$OS" = Darwin ] || echo -ldl)
"$CC" -std=c89 -pedantic -Wall -Wextra -O2 -o "$WORK/compare" "$DIR/compare.c"

if [ "$OS" = Darwin ]; then
	"$CC" -std=gnu99 -Wall -g -O2 -DGN_METAL $SANFLAGS -I"$LRC/include" -o "$WORK/mtlrender" "$ROOT/tests/glnegotiate/main.c" \
		-framework Metal -framework Foundation -lobjc
	echo "built: mtlrender, swdraw"
else
	# The library as the core unpacks it, its functions taken apart
	INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include -I$LRC/include"
	cat > "$WORK/unpack.c" <<-'C'
		#include <stdio.h>
		#include "GS/Renderers/Metal/GSMetalBank.h"
		int main(int argc, char** argv)
		{
			size_t size = 0;
			u8* library = gs_mtl_bank_open(argc > 1, &size);
			return !library || fwrite(library, 1, size, stdout) != size;
		}
	C
	"$CC" -O1 -w $INC -o "$WORK/unpack" "$WORK/unpack.c" "$METAL/GSMetalBank.c" "$LRC/encodings/encoding_rzstd.c" \
		"$LRC/encodings/encoding_xxh64.c"
	"$WORK/unpack" > "$WORK/bank.metallib"
	"$WORK/unpack" two > "$WORK/bank2.metallib"
	mkdir "$WORK/air"
	python3 -I "$ROOT/tests/mtlsim/air_native.py" "$WORK/air" "$WORK/bank.metallib" "$WORK/bank2.metallib"
	ls "$WORK"/air/*.ll | xargs -P "$JOBS" -I{} "$CLANG" -O2 -fPIC -Wno-override-module -c {} -o {}.o
	"$CC" -std=gnu99 -Wall -g -O2 -DGN_METAL $SANFLAGS -I"$LRC/include" -I"$ROOT/tests/mtlsim" -rdynamic -o "$WORK/mtlrender" \
		"$ROOT/tests/glnegotiate/main.c" "$ROOT/tests/mtlsim/mtlsim.c" "$WORK/air/air_native.c" "$WORK"/air/*.o \
		-ldl -lm -lpthread
	# (the OpenGL frontend for the same core, which takes its symbols too)
	"$CC" -std=gnu99 -Wall -g -O2 $SANFLAGS -I"$LRC/include" -I"$ROOT/tests/mtlsim" -I"$ROOT/3rdparty/glad/include" -rdynamic \
		-o "$WORK/glnegotiate" "$ROOT/tests/glnegotiate/main.c" "$ROOT/tests/mtlsim/mtlsim.c" "$WORK/air/air_native.c" \
		"$WORK"/air/*.o -ldl -lm -lpthread
	echo "built: mtlrender, its functions from the core's AIR, glnegotiate, swdraw"
fi

CORE=$LRPS2_METAL_CORE
SMALL=
if [ -z "$CORE" ]; then
	if [ -z "$GN_REQUIRE_GL$MTLRENDER_DIR" ]; then
		echo "skip: no core with the Metal renderer (GN_REQUIRE_GL=1 builds one, or set LRPS2_METAL_CORE)"
		exit 0
	fi
	TREE=${MTLRENDER_DIR:-$WORK/tree}
	mkdir -p "$TREE"
	(cd "$ROOT" && git ls-files -z -co --exclude-standard | tar -cf - --null -T -) | tar -xf - -C "$TREE"
	if [ "$OS" = Darwin ]; then
		OUT=pcsx2_libretro.dylib
		build() { make --no-print-directory -C "$TREE" platform=osx "$@"; }
	else
		OUT=pcsx2_libretro.so
		build() { make --no-print-directory -C "$TREE" HAVE_METAL=1 "METAL_INCDIR=$ROOT/tests/mtlsim" \
			"METAL_LIBS=-Wl,-z,undefs $SANFLAGS" ${SANFLAGS:+"CC=${CC} $SANFLAGS" "CXX=${CXX:-c++} $SANFLAGS"} "$@"; }
	fi
	build -j"$JOBS" > "$WORK/make.log" 2>&1 || { grep -E "error|Error" "$WORK/make.log" | head -20; tail -5 "$WORK/make.log"; exit 1; }
	CORE="$WORK/metal_core"
	cp "$TREE/$OUT" "$CORE"
	# ...and with rings so small that it is always waiting for some
	UNITS="$TREE/pcsx2/GS/Renderers/Metal/GSDeviceMTL.c $TREE/pcsx2/GS/Renderers/Metal/GSMetalStream.c $TREE/pcsx2/GS/Renderers/Metal/GSTextureMTL.c"
	touch $UNITS
	build -n 2>/dev/null | grep -E '(^| )-c .*Metal/GS[A-Za-z]*\.c' > "$WORK/units" || true
	[ "$(grep -c . "$WORK/units")" = 3 ] || { echo "  FAIL: no compile commands for the device"; exit 1; }
	while IFS= read -r cmd; do
		(cd "$TREE" && eval "$cmd -DGS_MTL_SMALL") > "$WORK/make2.log" 2>&1 || { cat "$WORK/make2.log"; exit 1; }
	done < "$WORK/units"
	build >> "$WORK/make2.log" 2>&1 || { tail -20 "$WORK/make2.log"; exit 1; }
	SMALL="$WORK/metal_small"
	cp "$TREE/$OUT" "$SMALL"
	touch $UNITS
	[ -n "$MTLRENDER_DIR" ] || rm -rf "$TREE"
	echo "built: the core, and with small rings"
fi

LIMIT=
said=
command -v timeout > /dev/null && LIMIT="timeout 900"
fail=0

# A case's BIOS and its frames
bios() {
	frames=$("$WORK/swdraw" --bios "$WORK/bios.bin" "$1" | sed -n 's/^frames //p')
	[ -n "$frames" ] && [ "$frames" -gt 30 ] || frames=30
}
# picture <harness> <core> <file> [settings]: 0 drawn, 1 failed, 77 nothing
# to draw with
picture() {
	exe=$1; core=$2; file=$3; shift 3
	rm -rf "$WORK/sd"
	mkdir -p "$WORK/sd"
	rc=0
	env GN_VERBOSE=1 GN_RGB=1 "GN_FRAMES=$frames" "GN_DUMP=$file" "LRPS2_BIOS=$WORK/bios.bin" "$@" $LIMIT "$exe" "$core" "$WORK/sd" \
		> "$WORK/log" 2>&1 || rc=$?
	# What Metal itself said of anything it refused, each once for the run
	grep -E "Metal: (no |a command buffer failed|the )|ssertion|MTL.*(rror|nvalid)" "$WORK/log" | sed 's/^ *\[core\] //' \
		| cut -c1-1200 >> "$WORK/refused" || true
	sort -u -o "$WORK/refused" "$WORK/refused"
	cp "$WORK/refused" "$KEEP/refused.txt"
	if [ $rc != 0 ]; then
		{ grep -E "FAIL|mtlsim:|rror" "$WORK/log" || tail -n 5 "$WORK/log"; } | sort | uniq -c | head -n 8
		return 1
	fi
	grep -q "^glnegotiate: skip" "$WORK/log" && return 77
	# (a sanitizer that goes on says so and no more: this renderer's)
	if grep -E "(Renderers/Metal|mtlsim)/.*runtime error" "$WORK/log" | sort | uniq -c | head -n 8 | grep .; then
		return 1
	fi
	if [ "$exe" = "$WORK/mtlrender" ]; then
		reads=$(sed -n 's/.*Metal: .* a draw reads its target //p' "$WORK/log" | head -n 1)
		grep -q "Metal: [0-9]* submissions" "$WORK/log" || { echo "  the core did not draw with Metal"; return 1; }
	fi
	made=$(sed -n 's/.* pipeline states (\([0-9]*\) during play.*/\1/p' "$WORK/log")
	[ "${made:-0}" = 0 ] || { echo "  $made pipeline states made during play"; return 1; }
}
# hold <case> <way> <picture> <reference>
hold() {
	near=$NEAR
	again=
	if [ "$OS" != Darwin ]; then
		case "$1 $2" in
			step_lines\ *GN_SCALE*) near=$LINES_2X ;;
			step_lines\ *) near=$LINES ;;
			sw_zclamp\ *) near=$ZCLAMP ;;
			step_gradients*) near=$GRADIENTS; again=$GRADIENTS_LEVEL ;;
		esac
	fi
	if d=$("$WORK/compare" "$3" "$4" $near) && { [ -z "$again" ] || d=$("$WORK/compare" "$3" "$4" $again); }; then
		printf '  %s, %s: %s\n' "$1" "$2" "$d"
	else
		echo "  FAIL: $1, $2: $d"
		fail=1
	fi
}

# Copies out of a target then drawn into, uploads into what is drawn with,
# readbacks, feedback in one draw and many, both alpha tests by primitive,
# the palettes, the shuffles, every blend class, lines and points
CASES="dest_alpha date_no_depth_full points aa1_line dual_blend mip_tw8 mip_shaded depth_states depth_narrowed display_large
 frame_ct32 frame_after_t4 t4_from_target t4_from_target_shaded palette_shaded clut_lines sibling_key_after_clut upload_whole
 upload_busy many_copies move_width_change width_overwritten copy_then_upload copy_cross_format alpha_under_depth
 readback_t4hh readback_two_targets feedback_chain feedback_own_pixel feedback_runs step_gradients sw_zclamp sw_fog_atest"
# (those that show nothing on a hardware renderer's frontend: dkrender)
if [ "$MTLRENDER_CASES" = all ]; then
	CASES=$(sed -n '/^CASES="/,/"$/p' "$ROOT/tests/swdraw/build.sh" | tr -d '"\\' | sed 's/^CASES=//' | tr ' ' '\n' \
		| grep -v -E '^(blur_in_place|big_triangles|vram_wrap_read|split_clear_no_display|gif_split|step_depth|reset_readback|reset_readback_one)$')
elif [ -n "$MTLRENDER_CASES" ]; then
	CASES=$MTLRENDER_CASES
fi
FEW="dest_alpha date_no_depth_full dual_blend points palette_shaded t4_from_target_shaded feedback_chain feedback_runs many_copies step_gradients sw_fog_atest"

# How near a picture has to be: off by one is rounding, and the stand-in
# rounds what it filters and blends in its own way, a GPU too
if [ "$OS" = Darwin ]; then
	NEAR="${MTLRENDER_NEAR:-2 5m}"
	WAYS="nofetch: copy: cover: one: one,nofetch:"
else
	NEAR="1 0"
	# What is further off, each pixel looked at in exact arithmetic. Lines
	# whose middle passes, or ends, within a thousandth of a pixel of where
	# two pixels meet, and a texel's edge as near: llvmpipe takes one side
	# and the stand-in the other (a sample moved by that much agrees).
	LINES="1 9"
	LINES_2X="1 10"
	ZCLAMP="1 3"
	# The mipmapped triangles are sampled at the logarithm of the texels a
	# pixel covers, for which llvmpipe has the straight line between powers
	# of two: up to 0.06 of a level, 15 in 255 here. Beyond that are ten
	# pixels, all within a thousandth of a texel of an edge. (The bilinear
	# ones are off by two: 8 bits of weight.)
	GRADIENTS="1 2882"
	GRADIENTS_LEVEL="15 24"
	# (llvmpipe has a sampler of 8-bit integers for the common formats,
	# further from the exact value than either)
	export GALLIVM_PERF=no_aos_sampling
	# mac: texture barriers, no attachment to read. plain: neither. refused,
	# wrong: an Apple GPU whose reads of the attachment do not build, or do
	# not read what they should, which the device finds out as it is made.
	# cover: the pipelines that stand in, throughout. old: a system that
	# has no AIR 2.0, and so no second colour to blend by; one: a GPU that
	# does not blend by it.
	WAYS=":mac :plain :refused :wrong cover: cover:mac :old :oldmac cover:oldmac :oldplain :onemac"
fi
WAYS_OF=${MTLRENDER_WAYS:-1}
[ "$WAYS_OF" = 2 ] && FEW=$CASES

for c in $CASES; do
	bios $c
	rc=0
	picture "$WORK/mtlrender" "$CORE" "$KEEP/$c.metal.ppm" || rc=$?
	if [ $rc = 77 ]; then
		echo "skip: no Metal device"
		exit ${MTLRENDER_NO_DEVICE:-0}
	fi
	if [ $rc != 0 ]; then
		echo "  FAIL: $c: the run failed"
		fail=1
		continue
	fi
	[ -n "$said" ] || { said=1; echo "a draw reads its target $reads"; }
	ref=
	if [ "$OS" != Darwin ]; then
		rc=0
		picture "$WORK/glnegotiate" "$CORE" "$KEEP/$c.ppm" LRPS2_TEST_GL_PROGRAMS=dynamic || rc=$?
		if [ $rc = 77 ]; then
			[ -z "$GN_REQUIRE_GL" ] || { echo "  FAIL: no OpenGL 4.5, and GN_REQUIRE_GL is set"; exit 1; }
			echo "skip: no OpenGL 4.5 context"
			exit 0
		fi
		[ $rc = 0 ] || { echo "  FAIL: $c: the OpenGL renderer's run failed"; fail=1; continue; }
		ref="$KEEP/$c.ppm"
	elif [ -n "$MTLRENDER_REFERENCE" ] && [ -f "$MTLRENDER_REFERENCE/$c.ppm" ]; then
		ref="$MTLRENDER_REFERENCE/$c.ppm"
	fi
	if [ -n "$ref" ]; then
		hold $c "Metal against OpenGL" "$KEEP/$c.metal.ppm" "$ref"
	else
		echo "  $c: drawn, and nothing to hold it to"
		ref="$KEEP/$c.metal.ppm"
	fi
	case " $(echo $FEW) " in *" $c "*) ;; *) continue ;; esac
	[ "$WAYS_OF" = 0 ] && continue
	for way in $WAYS ${SMALL:+small:}; do
		how=${way%%:*}; gpu=${way#*:}; core=$CORE; test=$how
		[ "$how" = small ] && { core=$SMALL; test=; }
		if picture "$WORK/mtlrender" "$core" "$WORK/way.ppm" "LRPS2_TEST_METAL=$test" "MTLSIM_GPU=$gpu"; then
			hold $c "$how$gpu" "$WORK/way.ppm" "$ref"
		else
			echo "  FAIL: $c, $how$gpu: the run failed"
			fail=1
		fi
	done
done

# Twice the size; the software renderer's picture shown by this one
if [ "$OS" != Darwin ]; then
	for how in "GN_SCALE=2x" "GN_OPTIONS=pcsx2_renderer=Software (HW)"; do
		for c in dest_alpha clut_lines feedback_runs display_large date_no_depth_full step_lines points; do
			bios $c
			if picture "$WORK/mtlrender" "$CORE" "$WORK/a.ppm" "$how" \
				&& picture "$WORK/glnegotiate" "$CORE" "$WORK/b.ppm" "$how" LRPS2_TEST_GL_PROGRAMS=dynamic; then
				hold $c "$how" "$WORK/a.ppm" "$WORK/b.ppm"
			else
				echo "  FAIL: $c, $how: the run failed"
				fail=1
			fi
		done
	done
fi

# What the core allocates in play, straight and from states
for c in many_copies feedback_runs upload_busy; do
	[ "$OS" = Darwin ] && break
	case "$SANFLAGS" in *address*) break ;; esac
	bios $c
	for how in straight runahead loads; do
		case $how in straight) mode=VN_PLAIN=1 ;; runahead) mode=VN_RUNAHEAD=1 ;; *) mode=VN_LOADS=1 ;; esac
		expect=
		[ $how = loads ] && expect=GN_EXPECT_IMAGES=0
		if ! picture "$WORK/mtlrender" "$CORE" "$WORK/a.ppm" $mode $expect VN_COUNT_ALLOCS=1 GN_FRAMES=100; then
			echo "  FAIL: $c ($how): the run failed"
			fail=1
			continue
		fi
		n=$(sed -n 's/.*allocations: \([0-9]*\) by the core during play.*/\1/p' "$WORK/log")
		if [ -z "$n" ]; then
			echo "  allocations during play: not counted here (glibc only)"
			break 2
		elif [ "$n" != 0 ]; then
			grep "allocation site" "$WORK/log" | head -n 8
			echo "  FAIL: $c ($how): $n allocations during play"
			fail=1
		else
			echo "  $c ($how): nothing allocated during play"
		fi
	done
done
[ $fail = 0 ] && echo "mtlrender: ok"
exit $fail
