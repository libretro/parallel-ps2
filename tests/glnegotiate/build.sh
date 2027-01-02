#!/bin/sh
# The GSdx OpenGL renderer on a frontend of its own (main.c): an OpenGL
# core context from EGL on a surfaceless display (Mesa's llvmpipe will
# do), the frontend's framebuffer to draw into, no window. Each of
# tests/swdraw's cases below boots on it, and its picture is read back
# and held against the Vulkan renderer's of the same case on
# tests/vknegotiate's frontend (lavapipe), which it matches to the pixel
# on Mesa; t4_from_target_shaded, which the Vulkan renderer draws through
# its 4-bit view of a target on the GPU, only has to run and present.
#
# Nothing is allocated during play, as tests/vknegotiate holds the other
# renderers to (vknegotiate/corealloc.h counts it).
#
# No program is built on the render thread: a new draw state draws with a
# dynamic program while the driver's threads compile its own; and each
# case presents the same picture with every program built as it is
# first drawn with (LRPS2_TEST_GL_PROGRAMS=sync) and with every draw drawn
# with a dynamic one (=dynamic).
#
# Runs the built core: pcsx2_libretro.so/.dll/.dylib at the top of the
# tree, or LRPS2_CORE. Without one, or without an OpenGL context, the
# harness is still compiled and the run is skipped (a failure with
# GN_REQUIRE_GL set, as CI sets it); without a Vulkan device the pictures
# are not compared. CFLAGS reaches the harnesses.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)

case "$(uname -s)" in
	MINGW*|MSYS*|CYGWIN*) CORE="$ROOT/pcsx2_libretro.dll";   LIBS="";    EXE=.exe ;;
	Darwin)               CORE="$ROOT/pcsx2_libretro.dylib"; LIBS="";    EXE= ;;
	*)                    CORE="$ROOT/pcsx2_libretro.so";    LIBS="-ldl -rdynamic"; EXE= ;;
esac
CORE=${LRPS2_CORE:-$CORE}

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
${CC:-cc} -std=c99 -pedantic -Wall -O2 ${CFLAGS} \
	-I "$ROOT/libretro/libretro-common/include" \
	-o "$WORK/glnegotiate$EXE" "$DIR/main.c" $LIBS
${CC:-cc} -std=c99 -pedantic -Wall -O2 ${CFLAGS} \
	-I "$ROOT/libretro/libretro-common/include" \
	-isystem "$ROOT/3rdparty/vulkan-headers/include" \
	-o "$WORK/vknegotiate$EXE" "$ROOT/tests/vknegotiate/main.c" $LIBS
${CC:-cc} -std=c89 -pedantic -Wall -Wno-long-long -O2 \
	-I "$ROOT/libretro/libretro-common/include" \
	-o "$WORK/swdraw$EXE" "$ROOT/tests/swdraw/main.c" $LIBS
echo "built: glnegotiate, vknegotiate, swdraw"

if [ ! -f "$CORE" ]; then
	if [ -n "$GN_REQUIRE_GL" ]; then
		echo "FAIL: no core at $CORE, and GN_REQUIRE_GL is set"
		exit 1
	fi
	echo "skip: no core at $CORE (build it, or set LRPS2_CORE)"
	exit 0
fi

SAME="dest_alpha points aa1_line dual_blend mip_tw8 depth_states frame_ct32 date_no_depth_full clut_lines sibling_key_after_clut upload_whole many_copies move_width_change feedback_chain feedback_own_pixel feedback_runs"
RUNS="t4_from_target_shaded"
# Each case runs for the frames it asks for (at least 30), so the
# picture compared is its finished one on both renderers, not whichever
# frame either reached at the 30th.
for c in $SAME $RUNS; do
	f=$("$WORK/swdraw$EXE" --bios "$WORK/$c.bin" $c | sed -n 's/^frames //p')
	[ -n "$f" ] && [ "$f" -gt 30 ] || f=30
	echo "$f" > "$WORK/$c.frames"
done

fail=0
vulkan=1
for c in $SAME $RUNS; do
	rm -rf "$WORK/gl" "$WORK/vk"
	mkdir -p "$WORK/gl" "$WORK/vk"
	if ! GN_VERBOSE=1 GN_RGB=1 GN_FRAMES=$(cat "$WORK/$c.frames") LRPS2_BIOS="$WORK/$c.bin" timeout 300 "$WORK/glnegotiate$EXE" "$CORE" "$WORK/gl" > "$WORK/$c.gl.log" 2>&1; then
		cat "$WORK/$c.gl.log"
		echo "  FAIL: $c on the OpenGL renderer"
		fail=1
		continue
	fi
	n=$(sed -n 's/.*OpenGL programs: \([0-9]*\) built on the render thread.*/\1/p' "$WORK/$c.gl.log")
	if [ "${n:-x}" != 0 ] && ! grep -q "^glnegotiate: skip" "$WORK/$c.gl.log"; then
		echo "  FAIL: $c: ${n:-?} programs built on the render thread"
		fail=1
	fi
	if grep -q "^glnegotiate: skip" "$WORK/$c.gl.log"; then
		cat "$WORK/$c.gl.log"
		exit 0
	fi
	g=$(sed -n 's/.*image: .*hash \([0-9a-f]*\)$/\1/p' "$WORK/$c.gl.log")
	# The draws that read what they draw: the two renderers alike is
	# not enough, both could lose the feedback the same way. Their pictures
	# are the GS's, as the software renderer's memory has it (swdraw):
	# the blocks read in turn halving the seed, and the own-pixel area
	# halved three times. feedback_runs is drawn in six runs of one draw,
	# each from a copy refreshed since the run before it.
	want=
	case $c in
		feedback_chain)     want=e8bc7b5f5fa58825 ;;
		feedback_own_pixel) want=7e5263dcb3ee4325 ;;
		feedback_runs)      want=7bcd57f9b7851025 ;;
	esac
	if [ -n "$want" ] && [ "$g" != "$want" ]; then
		echo "  FAIL: $c: the OpenGL renderer draws ${g:-nothing}, the GS's picture is $want"
		fail=1
		continue
	fi
	case " $RUNS " in *" $c "*) printf '  %s: OpenGL %s\n' $c "$g"; continue ;; esac
	[ $vulkan = 1 ] || { printf '  %s: OpenGL %s\n' $c "$g"; continue; }
	if ! VN_HASH_RGB=1 VN_HASH_IMAGE=1 VN_IDLE_BIOS=1 LRPS2_BIOS="$WORK/$c.bin" VN_FRAMES=$(cat "$WORK/$c.frames") \
			timeout 300 "$WORK/vknegotiate$EXE" "$CORE" "$WORK/vk" v2 > "$WORK/$c.vk.log" 2>&1; then
		cat "$WORK/$c.vk.log"
		echo "  FAIL: $c on the Vulkan renderer"
		fail=1
		continue
	fi
	if grep -q "^vknegotiate: skip" "$WORK/$c.vk.log"; then
		echo "  (no Vulkan device: the pictures are not compared)"
		vulkan=0
		printf '  %s: OpenGL %s\n' $c "$g"
		continue
	fi
	v=$(sed -n 's/.*image: .*hash \([0-9a-f]*\)$/\1/p' "$WORK/$c.vk.log" | tail -n 1)
	if [ -z "$g" ] || [ "$g" != "$v" ]; then
		echo "  FAIL: $c: the OpenGL renderer draws ${g:-nothing}, the Vulkan renderer ${v:-nothing}"
		fail=1
	else
		printf '  %s: the same picture on both renderers (%s)\n' $c "$g"
	fi
	# Every program of its own, built as it is first drawn with, and
	# every draw with a dynamic program: the same picture.
	for mode in sync dynamic; do
		rm -rf "$WORK/gl"
		mkdir -p "$WORK/gl"
		LRPS2_TEST_GL_PROGRAMS=$mode GN_RGB=1 GN_FRAMES=$(cat "$WORK/$c.frames") LRPS2_BIOS="$WORK/$c.bin" \
			timeout 300 "$WORK/glnegotiate$EXE" "$CORE" "$WORK/gl" > "$WORK/$c.gl$mode.log" 2>&1
		m=$(sed -n 's/.*image: .*hash \([0-9a-f]*\)$/\1/p' "$WORK/$c.gl$mode.log")
		if [ "$m" != "$v" ]; then
			echo "  FAIL: $c: the OpenGL renderer ($mode) draws ${m:-nothing}, the Vulkan renderer ${v:-nothing}"
			fail=1
		fi
	done
done

# The CPU sprite renderer (a hardware hack) draws many_copies' sprites
# on the CPU, through the software rasterizer's vertex buffer, on both
# renderers; its picture is its own, and the same on both.
if [ $vulkan = 1 ]; then
	c=many_copies
	CPU_SPRITES="pcsx2_enable_hw_hacks=enabled;pcsx2_cpu_sprite_size=5;pcsx2_cpu_sprite_level=Blended Sprites/Triangles"
	rm -rf "$WORK/gl" "$WORK/vk"
	mkdir -p "$WORK/gl" "$WORK/vk"
	if ! GN_RGB=1 GN_FRAMES=$(cat "$WORK/$c.frames") GN_OPTIONS="$CPU_SPRITES" LRPS2_BIOS="$WORK/$c.bin" timeout 300 "$WORK/glnegotiate$EXE" "$CORE" "$WORK/gl" > "$WORK/$c.cpu.gl.log" 2>&1; then
		cat "$WORK/$c.cpu.gl.log"
		echo "  FAIL: $c with CPU sprites on the OpenGL renderer"
		fail=1
	elif ! VN_HASH_RGB=1 VN_HASH_IMAGE=1 VN_IDLE_BIOS=1 VN_OPTIONS="$CPU_SPRITES" LRPS2_BIOS="$WORK/$c.bin" VN_FRAMES=$(cat "$WORK/$c.frames") \
			timeout 300 "$WORK/vknegotiate$EXE" "$CORE" "$WORK/vk" v2 > "$WORK/$c.cpu.vk.log" 2>&1; then
		cat "$WORK/$c.cpu.vk.log"
		echo "  FAIL: $c with CPU sprites on the Vulkan renderer"
		fail=1
	else
		g=$(sed -n 's/.*image: .*hash \([0-9a-f]*\)$/\1/p' "$WORK/$c.cpu.gl.log")
		v=$(sed -n 's/.*image: .*hash \([0-9a-f]*\)$/\1/p' "$WORK/$c.cpu.vk.log" | tail -n 1)
		p=$(sed -n 's/.*image: .*hash \([0-9a-f]*\)$/\1/p' "$WORK/$c.vk.log" | tail -n 1)
		if [ -z "$g" ] || [ "$g" != "$v" ]; then
			echo "  FAIL: $c with CPU sprites: the OpenGL renderer draws ${g:-nothing}, the Vulkan renderer ${v:-nothing}"
			fail=1
		elif [ "$v" = "$p" ]; then
			echo "  FAIL: $c with CPU sprites draws the GPU's picture ($v): the CPU sprite renderer did not run"
			fail=1
		else
			printf '  %s with CPU sprites: the same picture on both renderers (%s)\n' $c "$g"
		fi
	fi
fi

# The program cache on disk: a second run in the same directory reads
# the index the first wrote and builds its programs from the binaries,
# and draws the same picture.
c=upload_whole
rm -rf "$WORK/gl"
mkdir -p "$WORK/gl"
first=
for run in 1 2; do
	if ! GN_RGB=1 GN_VERBOSE=1 LRPS2_BIOS="$WORK/$c.bin" timeout 300 "$WORK/glnegotiate$EXE" "$CORE" "$WORK/gl" > "$WORK/$c.cache$run.log" 2>&1; then
		cat "$WORK/$c.cache$run.log"
		echo "  FAIL: $c, run $run on the program cache"
		fail=1
		break
	fi
	h=$(sed -n 's/.*image: .*hash \([0-9a-f]*\)$/\1/p' "$WORK/$c.cache$run.log")
	if [ $run = 1 ]; then
		first=$h
	elif ! grep -q "Read [1-9][0-9]* entries from" "$WORK/$c.cache$run.log"; then
		echo "  FAIL: $c: the second run did not read the program cache's index"
		fail=1
	elif [ -z "$h" ] || [ "$h" != "$first" ]; then
		echo "  FAIL: $c from the program cache draws ${h:-nothing}, not $first"
		fail=1
	else
		printf '  %s: the same picture from the program cache (%s)\n' $c "$h"
	fi
done

# A move out of a target the frame drew into and showed: llvmpipe,
# threaded, could copy the target from before the draw (the GL device's
# FinishBeforeCpuRead). Whether it did hung on how far its rasterizer
# had got, so one run proves little; with one rasterizer thread it read
# stale a third of the time, and sixteen runs all drawing the first
# run's picture leave about one chance in five hundred of missing it.
c=move_width_change
want=$(sed -n 's/.*image: .*hash \([0-9a-f]*\)$/\1/p' "$WORK/$c.gl.log")
if [ -n "$want" ]; then
	run=1
	while [ $run -le 16 ]; do
		rm -rf "$WORK/gl"
		mkdir -p "$WORK/gl"
		if ! LP_NUM_THREADS=1 GN_RGB=1 GN_FRAMES=$(cat "$WORK/$c.frames") LRPS2_BIOS="$WORK/$c.bin" timeout 300 \
				"$WORK/glnegotiate$EXE" "$CORE" "$WORK/gl" > "$WORK/$c.rerun.log" 2>&1; then
			cat "$WORK/$c.rerun.log"
			echo "  FAIL: $c, run $run of 16 on one rasterizer thread"
			fail=1
			break
		fi
		h=$(sed -n 's/.*image: .*hash \([0-9a-f]*\)$/\1/p' "$WORK/$c.rerun.log")
		if [ "$h" != "$want" ]; then
			echo "  FAIL: $c, run $run of 16 on one rasterizer thread, draws ${h:-nothing}, not $want"
			fail=1
			break
		fi
		run=$((run + 1))
	done
	[ $run -gt 16 ] && printf '  %s: the same picture in 16 runs on one rasterizer thread\n' $c
fi

# No display is set up here: the frame is the background colour, drawn
# into the frontend's framebuffer (not whichever was bound last) and
# handed over once (the harness fails on two video_cb calls in a
# retro_run, and on a GL error).
rm -rf "$WORK/gl"
mkdir -p "$WORK/gl"
"$WORK/swdraw$EXE" --bios "$WORK/split_clear_no_display.bin" split_clear_no_display > /dev/null
if GN_FRAMES=30 GN_EXPECT_IMAGES=0 LRPS2_BIOS="$WORK/split_clear_no_display.bin" timeout 300 \
	"$WORK/glnegotiate$EXE" "$CORE" "$WORK/gl" > "$WORK/nodisplay.log" 2>&1; then
	echo "  no display: one video_cb a retro_run"
else
	grep -E "FAIL" "$WORK/nodisplay.log"
	echo "  FAIL: no display: not one video_cb a retro_run"
	fail=1
fi

# The core's own allocations while it plays on the OpenGL renderer, as
# tests/vknegotiate counts them on the others (Linux, glibc): every one is
# a bug (AGENTS.md, "No allocation mid-game"), none is allowed. Over it,
# the sites are named (addr2line -f -C -e <core> <offset>). A row is a
# case and how it runs ("runahead": a same-instance state saved and
# loaded around every frame; "loads": the same with states for disk,
# after whose load the frame is a dupe).
counted=
for row in stream_ct32 depth_states mip_tw8 dest_alpha aa1_line culled_strip culled_fan many_sprites upload_split \
           draw_once:runahead many_textures_loop:runahead draw_once:loads; do
	c=${row%%:*}
	how=
	[ "$c" != "$row" ] && how=${row#*:}
	[ -f "$WORK/$c.bin" ] || "$WORK/swdraw$EXE" --bios "$WORK/$c.bin" $c > /dev/null
	rm -rf "$WORK/gl"
	mkdir -p "$WORK/gl"
	MODE=
	FR=60
	EXPECT=
	[ "$how" = runahead ] && MODE=VN_RUNAHEAD=1 && FR=100
	[ "$how" = loads ] && MODE=VN_LOADS=1 && FR=100 && EXPECT=GN_EXPECT_IMAGES=0
	env $MODE $EXPECT VN_COUNT_ALLOCS=1 GN_FRAMES=$FR LRPS2_BIOS="$WORK/$c.bin" timeout 300 \
		"$WORK/glnegotiate$EXE" "$CORE" "$WORK/gl" > "$WORK/$c.alloc.log" 2>&1
	rc=$?
	n=$(sed -n 's/.*allocations: \([0-9]*\) by the core during play.*/\1/p' "$WORK/$c.alloc.log")
	# (a run that failed counted nothing: that is the row failing, not a
	# platform where nothing is counted)
	if [ $rc != 0 ]; then
		grep -v "Unknown video format" "$WORK/$c.alloc.log" | tail -n 5
		echo "  FAIL: $c on the OpenGL renderer${how:+ ($how)}: the run failed"
		fail=1
		continue
	fi
	if [ -z "$n" ]; then
		echo "  allocations during play: not counted here (glibc on Linux only)"
		break
	fi
	counted=1
	if [ "$n" != 0 ]; then
		grep "allocation site" "$WORK/$c.alloc.log" | head -n 20
		echo "  FAIL: $c on the OpenGL renderer${how:+ ($how)}: the core allocates $n times during play"
		fail=1
	fi
done
[ -n "$counted" ] && [ $fail = 0 ] && echo "  allocations during play: none, ten cases in twelve rows on the OpenGL renderer, two with runahead, one with loads"

[ $fail = 0 ] || exit 1
echo "glnegotiate: ok"
