#!/bin/sh
# The deko3d renderer drawing, on a desktop. No console and no SDK is
# needed: ../dkgl is a deko3d that draws with OpenGL 4.5 (Mesa's llvmpipe
# will do), its programs the renderer's own GLSL as uam is given it, and
# ../glnegotiate's frontend is built onto it (GN_DEKO3D). What this
# cannot show is what the consoles' compilers, drivers and GPUs do.
#
# Each of tests/swdraw's cases below boots on it, and its picture is held
# to the OpenGL renderer's with its dynamic programs, which are the same
# GLSL. And dkgl holds what the renderer asks of deko3d to deko3d's rules,
# where a console would show garbage now and then: a barrier between what
# writes an image and what reads it (one that waits for the copy engine
# after a copy), no memory changed or let go of while a submission reads
# it, nothing read back before its fence, no image written that the
# frontend still has, alignments, and no memory block made during play.
#
# Then once more with the renderer built as the Switch 2 has it, whose
# clip space is turned over, and with its rings, command memory and image
# heap so small that it is always waiting for some (GS_DK_SMALL); and nothing is allocated during play, with
# states taken and loaded as runahead does too.
#
# Runs a core built with HAVE_DEKO3D=1, which it makes in a copy of the
# tree (DKRENDER_DIR, kept there if it is given), or LRPS2_DEKO3D_CORE,
# made with
#   make HAVE_DEKO3D=1 DEKO3D_INCDIR=tests/dkgl DEKO3D_LIBS=-Wl,-z,undefs
# (the harness has deko3d's symbols). A core is a long build: without
# GN_REQUIRE_GL, DKRENDER_DIR or a core the harness is compiled and the
# run skipped, as it is without an OpenGL 4.5 context.
#
# DKRENDER_CASES names the cases to run, "all" for all of tests/swdraw's
# that show a picture; GN_SCALE the scale (1x).
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
LRC="$ROOT/libretro/libretro-common"
CC=${CC:-cc}
if [ "$(uname -s)" != Linux ]; then
	echo "dkrender: skipped (Linux only: EGL, and symbols the core takes from the harness)"
	exit 0
fi
JOBS=${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include -I$LRC/include -I$ROOT/3rdparty/glad/include -I$ROOT/tests/dkgl"
for f in 3rdparty/glad/src/glad.c libretro/libretro-common/encodings/encoding_rzstd.c \
		libretro/libretro-common/encodings/encoding_xxh64.c; do
	"$CC" -O2 -w $INC -c "$ROOT/$f" -o "$WORK/$(basename "$f").o"
done
for s2 in "" 2; do
	for f in tests/dkgl/dkgl.c pcsx2/GS/Renderers/Deko3D/GSDekoBank.c pcsx2/GS/Renderers/Deko3D/GSDekoPrograms.c; do
		"$CC" -std=gnu99 -Wall -Wno-unused-function ${s2:+-D__SWITCH2__} -O2 $INC -c "$ROOT/$f" -o "$WORK/$(basename "$f")$s2.o2"
	done
	"$CC" -std=gnu99 -Wall -O2 -DGN_DEKO3D $INC -rdynamic -o "$WORK/dkrender$s2" "$ROOT/tests/glnegotiate/main.c" \
		"$WORK"/*.c.o "$WORK/dkgl.c$s2.o2" "$WORK/GSDekoBank.c$s2.o2" "$WORK/GSDekoPrograms.c$s2.o2" -ldl -lm
done
# (the OpenGL frontend for the same core, which takes its symbols too)
"$CC" -std=gnu99 -Wall -O2 -I"$LRC/include" -rdynamic -o "$WORK/glnegotiate" "$ROOT/tests/glnegotiate/main.c" \
	"$WORK"/*.c.o "$WORK/dkgl.c.o2" "$WORK/GSDekoBank.c.o2" "$WORK/GSDekoPrograms.c.o2" -ldl -lm
"$CC" -std=c89 -pedantic -Wall -Wno-long-long -O2 -I"$LRC/include" -o "$WORK/swdraw" "$ROOT/tests/swdraw/main.c" -ldl
echo "built: dkrender, for the Switch 2 too, glnegotiate, swdraw"

CORE=$LRPS2_DEKO3D_CORE
CORE2=
if [ -z "$CORE" ]; then
	if [ -z "$GN_REQUIRE_GL$DKRENDER_DIR" ]; then
		echo "skip: no core with the deko3d renderer (GN_REQUIRE_GL=1 builds one, or set LRPS2_DEKO3D_CORE)"
		exit 0
	fi
	TREE=${DKRENDER_DIR:-$WORK/tree}
	mkdir -p "$TREE"
	# The tracked files and new ones, only what is newer than the copy's
	(cd "$ROOT" && git ls-files -z -co --exclude-standard | xargs -0 cp -upf --parents -t "$TREE/")
	BUILD="make --no-print-directory -C $TREE HAVE_DEKO3D=1 DEKO3D_INCDIR=$ROOT/tests/dkgl DEKO3D_LIBS=-Wl,-z,undefs"
	$BUILD -j"$JOBS" > "$WORK/make.log" 2>&1 || { grep -E "error|Error" "$WORK/make.log" | head -20; exit 1; }
	CORE="$WORK/deko3d.so"
	cp "$TREE/pcsx2_libretro.so" "$CORE"
	# The Switch 2's: the device and its programs built for it
	UNITS="$TREE/pcsx2/GS/Renderers/Deko3D/GSDeviceDK.c $TREE/pcsx2/GS/Renderers/Deko3D/GSDekoBank.c $TREE/pcsx2/GS/Renderers/Deko3D/GSTextureDK.c"
	touch $UNITS
	$BUILD -n 2>/dev/null | grep -E '(^| )-c .*Deko3D/GS[A-Za-z]*\.c' > "$WORK/units"
	[ "$(wc -l < "$WORK/units")" = 3 ] || { echo "  FAIL: no compile commands for the device"; exit 1; }
	while IFS= read -r cmd; do
		(cd "$TREE" && eval "$cmd -D__SWITCH2__ -DGS_DK_SMALL") > "$WORK/make2.log" 2>&1 || { cat "$WORK/make2.log"; exit 1; }
	done < "$WORK/units"
	$BUILD >> "$WORK/make2.log" 2>&1 || { tail -20 "$WORK/make2.log"; exit 1; }
	CORE2="$WORK/drako3d.so"
	cp "$TREE/pcsx2_libretro.so" "$CORE2"
	touch $UNITS
	[ -n "$DKRENDER_DIR" ] || rm -rf "$TREE"
	echo "built: the core, and as the Switch 2 has the device"
fi

# One case, on harness $1 with core $2: its picture's hash, or its log
# and none if the run failed
picture() {
	rm -rf "$WORK/sd"
	mkdir -p "$WORK/sd"
	if ! GN_RGB=1 GN_FRAMES=$frames LRPS2_BIOS="$WORK/bios.bin" timeout 600 "$1" "$2" "$WORK/sd" > "$WORK/log" 2>&1; then
		grep FAIL "$WORK/log" | sort | uniq -c | head -n 8 >&2
		return 0
	fi
	grep -q "^glnegotiate: skip" "$WORK/log" && { echo skip; return 0; }
	sed -n 's/.*image: .*hash \([0-9a-f]*\)$/\1/p' "$WORK/log"
}
bios() {
	frames=$("$WORK/swdraw" --bios "$WORK/bios.bin" "$1" | sed -n 's/^frames //p')
	[ -n "$frames" ] && [ "$frames" -gt 30 ] || frames=30
}

# Copies out of a target then drawn into, uploads into what is drawn with,
# readbacks, feedback in one draw and many, both alpha tests by primitive,
# the palettes, the shuffles, every blend class, lines and points
CASES="dest_alpha date_no_depth_full points aa1_line dual_blend mip_tw8 mip_shaded depth_states depth_narrowed display_large
 frame_ct32 frame_after_t4 t4_from_target t4_from_target_shaded palette_shaded clut_lines sibling_key_after_clut upload_whole
 upload_busy many_copies move_width_change width_overwritten copy_then_upload copy_cross_format alpha_under_depth
 readback_t4hh readback_two_targets feedback_chain feedback_own_pixel feedback_runs step_gradients sw_zclamp sw_fog_atest"
# (blur_in_place, big_triangles, vram_wrap_read, split_clear_no_display,
# gif_split and step_depth show nothing on a hardware renderer's
# frontend; a GS reset leaves reset_readback's screen blank, which the
# OpenGL renderer shows as one stretched texel)
if [ "$DKRENDER_CASES" = all ]; then
	CASES=$(sed -n '/^CASES="/,/"$/p' "$ROOT/tests/swdraw/build.sh" | tr -d '"\\' | sed 's/^CASES=//' | tr ' ' '\n' \
		| grep -v -E '^(blur_in_place|big_triangles|vram_wrap_read|split_clear_no_display|gif_split|step_depth|reset_readback|reset_readback_one)$')
elif [ -n "$DKRENDER_CASES" ]; then
	CASES=$DKRENDER_CASES
fi

fail=0
for c in $CASES; do
	bios $c
	d=$(picture "$WORK/dkrender" "$CORE")
	if [ "$d" = skip ]; then
		[ -z "$GN_REQUIRE_GL" ] || { echo "  FAIL: no OpenGL 4.5, and GN_REQUIRE_GL is set"; exit 1; }
		echo "skip: no OpenGL 4.5 context"
		exit 0
	fi
	g=$(LRPS2_TEST_GL_PROGRAMS=dynamic picture "$WORK/glnegotiate" "$CORE")
	if [ -z "$d" ] || [ "$d" != "$g" ]; then
		echo "  FAIL: $c: the deko3d renderer draws ${d:-nothing}, the OpenGL renderer ${g:-nothing}"
		fail=1
		continue
	fi
	if [ -n "$CORE2" ]; then
		d=$(picture "$WORK/dkrender2" "$CORE2")
		if [ "$d" != "$g" ]; then
			echo "  FAIL: $c: the Switch 2's draws ${d:-nothing}, the OpenGL renderer $g"
			fail=1
			continue
		fi
	fi
	printf '  %s: the same picture (%s)\n' $c "$g"
done

# What the core allocates in play, straight and from states
for c in many_copies feedback_runs upload_busy; do
	bios $c
	for how in straight runahead loads; do
		rm -rf "$WORK/sd"
		mkdir -p "$WORK/sd"
		case $how in straight) mode= ;; runahead) mode=VN_RUNAHEAD=1 ;; *) mode="VN_LOADS=1 GN_EXPECT_IMAGES=0" ;; esac
		rc=0
		env $mode VN_COUNT_ALLOCS=1 GN_FRAMES=100 LRPS2_BIOS="$WORK/bios.bin" timeout 600 "$WORK/dkrender" "$CORE" "$WORK/sd" \
			> "$WORK/log" 2>&1 || rc=$?
		n=$(sed -n 's/.*allocations: \([0-9]*\) by the core during play.*/\1/p' "$WORK/log")
		if [ $rc != 0 ]; then
			tail -n 5 "$WORK/log"
			echo "  FAIL: $c ($how): the run failed"
			fail=1
		elif [ -z "$n" ]; then
			echo "  allocations during play: not counted here (glibc only)"
			break 2
		elif [ "$n" != 0 ]; then
			grep "allocation site" "$WORK/log" | head -n 8
			echo "  FAIL: $c ($how): $n allocations during play"
			fail=1
		else
			echo "  $c ($how): nothing allocated during play"
		fi
		# 20000 copies between two textures, in order among themselves: a
		# barrier or two a frame, where draws and copies meet, not one each
		b=$(sed -n 's/.*deko3d: .*barriers (\([0-9]*\) full)$/\1/p' "$WORK/log")
		if [ $c = many_copies ] && [ $rc = 0 ]; then
			if [ "${b:-9999}" -gt 1000 ]; then
				echo "  FAIL: $c ($how): ${b:-uncounted} full barriers"
				fail=1
			else
				echo "  $c ($how): $b full barriers"
			fi
		fi
	done
done
[ $fail = 0 ] && echo "dkrender: ok"
exit $fail
