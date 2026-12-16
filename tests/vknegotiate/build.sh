#!/bin/sh
# The GSdx Vulkan renderer's context negotiation against a frontend that
# speaks version 2 (device made through its wrapper), one whose wrapper
# fails the first, explicit-GPU attempt, and one that speaks version 1
# only. Each boots, runs frames and tears down; see main.c.
#
# Runs the built core: pcsx2_libretro.so/.dll/.dylib at the top of the
# tree, or LRPS2_CORE. Without one, or without a Vulkan device (lavapipe
# will do), the harness is still compiled and the run is skipped. Set
# LRPS2_BIOS to a real BIOS image to also require frames as images.
# tests/swdraw/main.c is built here too, for a BIOS image of its own.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)

case "$(uname -s)" in
	MINGW*|MSYS*|CYGWIN*) CORE="$ROOT/pcsx2_libretro.dll";   LIBS="" ;;
	Darwin)               CORE="$ROOT/pcsx2_libretro.dylib"; LIBS="" ;;
	# (-rdynamic: the core's allocations come to this frontend's malloc,
	# for VN_COUNT_ALLOCS)
	*)                    CORE="$ROOT/pcsx2_libretro.so";    LIBS="-ldl -rdynamic" ;;
esac
CORE=${LRPS2_CORE:-$CORE}

# C99, not C89: the Vulkan headers are. CFLAGS reaches the harness, so
# that against a sanitizer core its own reads of what the core handed
# over are checked too (-fsanitize=address,undefined).
${CC:-cc} -std=c99 -pedantic -Wall -O2 ${CFLAGS} \
	-I "$ROOT/libretro/libretro-common/include" \
	-isystem "$ROOT/3rdparty/vulkan-headers/include" \
	-o "$DIR/vknegotiate" "$DIR/main.c" $LIBS
echo "built: $DIR/vknegotiate"

if [ ! -f "$CORE" ]; then
	echo "skip: no core at $CORE (build it, or set LRPS2_CORE)"
	exit 0
fi

for mode in v2 v2retry v1; do
	SCRATCH=$(mktemp -d)
	if ! timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" $mode; then
		rm -rf "$SCRATCH"
		echo "  FAIL: Vulkan negotiation, $mode frontend"
		exit 1
	fi
	rm -rf "$SCRATCH"
done

# paraLLEl-GS builds its device through Granite's Context, which enables
# whatever the driver offers that Granite has a use for; the wrapper fails
# on any extension in its unwanted list (mesh shaders, ray query, device
# generated commands, profiling and crash-dump layers...).
SCRATCH=$(mktemp -d)
if ! VN_RENDERER=paraLLEl-GS timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
	rm -rf "$SCRATCH"
	echo "  FAIL: Vulkan negotiation, paraLLEl-GS device extensions"
	exit 1
fi
rm -rf "$SCRATCH"
echo "  paraLLEl-GS device: no extension the core has no use for"

# paraLLEl-GS asks for the graphics queue and one queue for uploads, as
# separate from it as the device allows; never a third (nothing runs on
# an async compute queue). Families: g graphics, c compute, t transfer.
SCRATCH=$(mktemp -d)
for q in "gct:1=0x1" "gct:2=0x2" "gct:3=0x2" "gct:1,t:1,c:1=0x1,1x1" \
	"gct:16,t:2,ct:8=0x1,1x1" "gct:1,ct:4=0x1,1x1" "gct:1,c:2=0x1,1x1" "t:1,gct:1=0x1,1x1"; do
	if ! VN_RENDERER=paraLLEl-GS VN_QUEUE_FAMILIES="${q%%=*}" VN_EXPECT_QUEUES="${q#*=}" \
		timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SCRATCH/q.log" 2>&1; then
		cat "$SCRATCH/q.log"
		rm -rf "$SCRATCH"
		echo "  FAIL: paraLLEl-GS queues for families ${q%%=*}"
		exit 1
	fi
done
rm -rf "$SCRATCH"
echo "  paraLLEl-GS queues: graphics, and one for uploads where the device has one"

# The utility pipelines are the warm-up thread's, not the render
# thread's. A build without HAVE_THREADS compiles all of them on the
# render thread while the device is made -- which is what every CMake
# build shipped once the warm-up thread came in (issue #195's log).
SCRATCH=$(mktemp -d)
LOG="$SCRATCH/log"
if ! VN_VERBOSE=1 timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 >"$LOG" 2>&1; then
	cat "$LOG"
	rm -rf "$SCRATCH"
	echo "  FAIL: Vulkan negotiation, verbose run"
	exit 1
fi
UTIL=$(grep "Vulkan utility pipelines:" "$LOG" | head -n 1)
case "$UTIL" in
	*": 0 built on the render thread creating the device, 0 at first use, "*" on the warm-up thread"*)
		;;
	*)
		echo "  $UTIL"
		rm -rf "$SCRATCH"
		echo "  FAIL: utility pipelines built on the render thread (no HAVE_THREADS?)"
		exit 1 ;;
esac
case "$UTIL" in
	*", 0 on the warm-up thread"*)
		rm -rf "$SCRATCH"
		echo "  FAIL: the warm-up thread built no utility pipelines"
		exit 1 ;;
esac
rm -rf "$SCRATCH"
echo "  utility pipelines: all on the warm-up thread"

# A pipeline cache with junk after its header, left by a run before, and
# the SPIR-V cache a build that compiled its shaders at run time kept: the
# next run goes on with whatever the driver makes of the one, and takes
# the other away.
SCRATCH=$(mktemp -d)
if ! timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 ||
   ! VN_CORRUPT_PIPELINE_CACHE=1 timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
	rm -rf "$SCRATCH"
	echo "  FAIL: Vulkan negotiation, corrupt pipeline cache"
	exit 1
fi
if [ -e "$SCRATCH/pcsx2/cache/vulkan_shaders.idx" ] || [ -e "$SCRATCH/pcsx2/cache/vulkan_shaders.bin" ]; then
	rm -rf "$SCRATCH"
	echo "  FAIL: the old SPIR-V cache was left"
	exit 1
fi
rm -rf "$SCRATCH"

# A GIF packet that is still being sent when the state is saved
# (tests/swdraw's gif_split case, its BIOS image written by that harness):
# the state saved straight after its load is again the one loaded, on
# both renderers.
SCRATCH=$(mktemp -d)
${CC:-cc} -std=c89 -pedantic -Wall -Wno-long-long -O2 \
	-I "$ROOT/libretro/libretro-common/include" \
	-o "$SCRATCH/swdraw" "$ROOT/tests/swdraw/main.c" $LIBS
"$SCRATCH/swdraw" --bios "$SCRATCH/gif_split.bin" gif_split
for renderer in Vulkan paraLLEl-GS; do
	if ! VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/gif_split.bin" VN_RENDERER=$renderer \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
		rm -rf "$SCRATCH"
		echo "  FAIL: savestate mid-packet, $renderer"
		exit 1
	fi
done

# Debug labels, regions and object names are for a tool that reads them.
# None is attached here, so drawing on paraLLEl-GS records none: each was
# a formatted string and a driver call per pass, frame after frame.
"$SCRATCH/swdraw" --bios "$SCRATCH/depth_narrowed.bin" depth_narrowed
VN_COUNT_CALLS=1 VN_FRAMES=40 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/depth_narrowed.bin" VN_RENDERER=paraLLEl-GS \
	timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SCRATCH/labels.log" 2>&1 || true
marks=$(grep 'run [0-9]*: calls' "$SCRATCH/labels.log" | grep -oE '(labels|names)=[0-9]+' | cut -d= -f2 | awk '{ n += $1 } END { print n + 0 }')
draws=$(sed -n 's/.*run 40: calls.* draw=\([0-9]*\).*/\1/p' "$SCRATCH/labels.log")
if ! grep -q "vknegotiate v2: ok" "$SCRATCH/labels.log" || [ -z "$draws" ] || [ "$marks" -ne 0 ]; then
	rm -rf "$SCRATCH"
	echo "  FAIL: paraLLEl-GS with no tool attached: $marks debug labels and names, ${draws:-no} draws a frame"
	exit 1
fi
echo "  paraLLEl-GS with no tool attached: no debug labels or names, $draws draw a frame"

# A copy out of a block, then an upload over that block in the same
# packet: the copy reads what was there before the upload, and the state
# holds the block it went to. paraLLEl-GS only: the Vulkan renderer's
# state holds local memory, which a copy between targets does not reach.
"$SCRATCH/swdraw" --bios "$SCRATCH/copy_then_upload.bin" copy_then_upload
if ! VN_EXPECT_RUN=78563412 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/copy_then_upload.bin" VN_RENDERER=paraLLEl-GS \
		timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
	rm -rf "$SCRATCH"
	echo "  FAIL: copy then upload, paraLLEl-GS"
	exit 1
fi

# Local to host transfers into RAM, the second of 4-bit pixels: RAM holds
# the pixels, on both renderers.
"$SCRATCH/swdraw" --bios "$SCRATCH/readback_t4hh.bin" readback_t4hh
for renderer in Vulkan paraLLEl-GS; do
	if ! VN_EXPECT_RUN=55555555 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/readback_t4hh.bin" VN_RENDERER=$renderer \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
		rm -rf "$SCRATCH"
		echo "  FAIL: 4-bit readback, $renderer"
		exit 1
	fi
done

# Sprites each reading the block an earlier one wrote in the same batch,
# a page or more away: the GS reads the write. paraLLEl-GS took such small
# sprites for a warp sampling at a bias and drew them all from the frame as
# it was before the batch, leaving the chain's later blocks black; it now
# checks their pages for the batch's writes. own_pixel reads its own pixels.
for c in feedback_chain:101e1e1e feedback_runs:02030303 feedback_own_pixel:101e1e1e; do
	case_name=${c%%:*}
	fr=$("$SCRATCH/swdraw" --bios "$SCRATCH/$case_name.bin" $case_name | sed -n 's/^frames //p')
	for renderer in Vulkan paraLLEl-GS; do
		if ! VN_FRAMES=${fr:-40} VN_EXPECT_RUN=${c#*:} VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$case_name.bin" VN_RENDERER=$renderer \
				timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
			rm -rf "$SCRATCH"
			echo "  FAIL: $case_name, $renderer: a sprite does not read what the one before it wrote"
			exit 1
		fi
	done
done
echo "  feedback chains: each sprite reads the block the one before it wrote"

# A TEX0 write with MTBA set, of a texture wider than it is tall: MIPTBP1
# from the width alone (GSMipTable.h), level 1 where the GS puts it. The
# Vulkan renderer samples level 0 in this case, so it is not asked.
fr=$("$SCRATCH/swdraw" --bios "$SCRATCH/mtba_nonsquare.bin" mtba_nonsquare | sed -n 's/^frames //p')
for renderer in paraLLEl-GS "Software (HW)"; do
	if ! VN_FRAMES=${fr:-40} VN_EXPECT_RUN=40202830 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/mtba_nonsquare.bin" \
			VN_RENDERER="$renderer" timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
		rm -rf "$SCRATCH"
		echo "  FAIL: mtba_nonsquare, $renderer: level 1 not where MTBA put it"
		exit 1
	fi
done
echo "  MTBA: level 1 of a texture wider than tall where the GS puts it"

# A local to host transfer read in two parts with a packet between: the
# first part holds the top rows, the second the bottom ones, on both
# renderers. readback_t4hh above reads each transfer whole.
"$SCRATCH/swdraw" --bios "$SCRATCH/readback_parts.bin" readback_parts
for renderer in Vulkan paraLLEl-GS; do
	if ! VN_EXPECT_RUN=00112233,00445566 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/readback_parts.bin" VN_RENDERER=$renderer \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
		rm -rf "$SCRATCH"
		echo "  FAIL: readback in two parts, $renderer"
		exit 1
	fi
done

# A buffer one page column wide drawn at its two columns in turn over the
# pages of a depth buffer of another width, a 24-bit Z laying each next
# column down, twice: the second row of pages read back holds what the
# GS leaves there, on both renderers.
"$SCRATCH/swdraw" --bios "$SCRATCH/column_passes.bin" column_passes
for renderer in Vulkan paraLLEl-GS; do
	if ! VN_EXPECT_RUN=00181818,00505050,00404040 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/column_passes.bin" VN_RENDERER=$renderer \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
		rm -rf "$SCRATCH"
		echo "  FAIL: column passes, $renderer"
		exit 1
	fi
done

# A buffer's alpha laid down once, then every frame a 24-bit depth
# buffer and a colour draw with its alpha masked written over its pages
# (the colour draw as wide as the buffer, wider, or one page wide at the
# depth buffer's own base), and the alpha read as PSMT8H through a
# palette: what was laid down, on both renderers, and still after a state
# saved by one is loaded.
for c in alpha_under_depth alpha_under_depth_wide alpha_under_depth_strip; do
	"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c
	for renderer in Vulkan paraLLEl-GS; do
		if ! VN_EXPECT_RUN=40404040,c0c0c0c0,58585858,d8d8d8d8 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER=$renderer \
				timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
			rm -rf "$SCRATCH"
			echo "  FAIL: $c, $renderer"
			exit 1
		fi
	done
done

# The same with the alpha uploaded and read as a texture too large for
# the hash cache (alpha_under_depth_big), the effect one page wide at the
# depth buffer's base: the colour draw's mask keeps the byte the texture
# lives in, so GSdx keeps the texture's pages rather than loading the one
# the draw touched again every frame. The Vulkan renderer's uploads a
# steady frame make are counted: the buffer's RGB the depth draw dirtied,
# loaded before the effect, is the one; the texture adds none.
c=alpha_under_depth_big
"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c
for renderer in Vulkan paraLLEl-GS; do
	if ! VN_EXPECT_RUN=40404040,c0c0c0c0,58585858,d8d8d8d8 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER=$renderer \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
		rm -rf "$SCRATCH"
		echo "  FAIL: $c, $renderer"
		exit 1
	fi
done
VN_COUNT_CALLS=1 VN_FRAMES=40 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER=Vulkan \
	timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SCRATCH/$c.log" 2>&1 || true
uploads=$(sed -n 's/.*run 40: calls.* b2i=\([0-9]*\).*/\1/p' "$SCRATCH/$c.log")
if ! grep -q 'run 40: calls' "$SCRATCH/$c.log" || [ "${uploads:-0}" -gt 1 ]; then
	rm -rf "$SCRATCH"
	echo "  FAIL: $c: a steady frame on Vulkan uploads ${uploads:-nothing counted} textures, the dirtied RGB alone expected"
	exit 1
fi
echo "  alpha under a masked colour draw: its texture stays loaded (${uploads:-0} upload a frame)"

# A buffer's alpha laid down once, then every frame a constant 24-bit Z
# written over one of its pages through a depth buffer of another width,
# and the buffer's pages taken by colour draws of other widths, with their
# alpha masked, before the alpha is read as PSMT8H through a palette: what
# was laid down, on both renderers, and still after a state saved by one
# is loaded. The Z leaves the page's alpha to the buffer as it leaves.
c=alpha_dirtied_parked
"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c
for renderer in Vulkan paraLLEl-GS; do
	if ! VN_EXPECT_RUN=40404040,c0c0c0c0,58585858,d8d8d8d8 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER=$renderer \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
		rm -rf "$SCRATCH"
		echo "  FAIL: $c, $renderer"
		exit 1
	fi
done

# A depth buffer ten pages wide, drawn every frame, whose pages a colour
# draw two pages wide then takes with its alpha masked, before they are
# read as a texture at that width (depth_narrowed): the same picture on
# every renderer, and on the Vulkan renderer no image copy a frame. GSdx
# lays the depth's pages out at the draw's width as it converts them, a
# draw a run of pages, rather than converting the whole buffer and
# copying the pages over after.
c=depth_narrowed
"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c
narrowed() { VN_HASH_RGB=1 VN_HASH_IMAGE=1 VN_COUNT_CALLS=1 VN_FRAMES=40 VN_EXPECT_RUN=00102030,00405060,00123456 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER="$1" \
	timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SCRATCH/$c.$2.log" 2>&1 || true
	grep -q "vknegotiate v2: ok" "$SCRATCH/$c.$2.log" && sed -n 's/.*image: .*, hash \([0-9a-f]*\).*/\1/p' "$SCRATCH/$c.$2.log" | sort -u | tr '\n' ' '; }
vk=$(narrowed Vulkan vk); pgs=$(narrowed paraLLEl-GS pgs); sw=$(narrowed "Software (HW)" sw)
copies=$(sed -n 's/.*run 40: calls.* copyimg=\([0-9]*\).*/\1/p' "$SCRATCH/$c.vk.log")
draws=$(sed -n 's/.*run 40: calls.* draw=\([0-9]*\).*/\1/p' "$SCRATCH/$c.vk.log")
if [ -z "$vk" ] || [ "$vk" != "$pgs" ] || [ "$vk" != "$sw" ] || [ -n "$copies" ] || [ -z "$draws" ] || [ "$draws" -lt 3 ]; then
	rm -rf "$SCRATCH"
	echo "  FAIL: $c: Vulkan ${vk:-none}(${copies:-0} copies, ${draws:-0} draws a frame), paraLLEl-GS ${pgs:-none}, software ${sw:-none}"
	exit 1
fi
echo "  a depth buffer taken by a narrower colour draw: the same picture on every renderer, no image copy a frame"

# A buffer drawn four pages wide and then five every frame, each draw
# covering every one of its pages and keeping nothing of them, before it
# is read as a texture (width_overwritten): the same picture on every
# renderer, and on the Vulkan renderer no image copy a frame. GSdx moves
# a target's pages to the other width's places when a draw comes at it;
# a draw that overwrites every page leaves nothing to move.
c=width_overwritten
"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c
overwritten() { VN_HASH_RGB=1 VN_HASH_IMAGE=1 VN_COUNT_CALLS=1 VN_FRAMES=40 VN_EXPECT_RUN=80102030,80405060 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER="$1" \
	timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SCRATCH/$c.$2.log" 2>&1 || true
	grep -q "vknegotiate v2: ok" "$SCRATCH/$c.$2.log" && sed -n 's/.*image: .*, hash \([0-9a-f]*\).*/\1/p' "$SCRATCH/$c.$2.log" | sort -u | tr '\n' ' '; }
vk=$(overwritten Vulkan vk); pgs=$(overwritten paraLLEl-GS pgs); sw=$(overwritten "Software (HW)" sw)
copies=$(sed -n 's/.*run 40: calls.* copyimg=\([0-9]*\).*/\1/p' "$SCRATCH/$c.vk.log")
draws=$(sed -n 's/.*run 40: calls.* draw=\([0-9]*\).*/\1/p' "$SCRATCH/$c.vk.log")
if [ -z "$vk" ] || [ "$vk" != "$pgs" ] || [ "$vk" != "$sw" ] || [ -n "$copies" ] || [ -z "$draws" ] || [ "$draws" -lt 3 ]; then
	rm -rf "$SCRATCH"
	echo "  FAIL: $c: Vulkan ${vk:-none}(${copies:-0} copies, ${draws:-0} draws a frame), paraLLEl-GS ${pgs:-none}, software ${sw:-none}"
	exit 1
fi
echo "  a buffer overwritten at two widths in turn: the same picture on every renderer, no image copy a frame"

# A buffer blurred in place every frame, a column of 32 at a time, each
# column a sprite reading the buffer linear a texel to the side of where
# it draws (blur_in_place): the readback on every renderer, and on
# paraLLEl-GS the columns in one render pass. paraLLEl-GS reads such a
# blur's source as it was before the pass rather than ending the pass
# at every column whose page the last one wrote.
c=blur_in_place
"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c
for renderer in Vulkan "Software (HW)"; do
	if ! VN_EXPECT_RUN=ffffffff VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER="$renderer" \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SCRATCH/$c.log" 2>&1; then
		rm -rf "$SCRATCH"
		echo "  FAIL: $c, $renderer"
		exit 1
	fi
done
VN_COUNT_CALLS=1 VN_FRAMES=40 VN_EXPECT_RUN=ffffffff VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER=paraLLEl-GS \
	timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SCRATCH/$c.log" 2>&1 || true
passes=$(sed -n 's/.*run 40: calls.* dispatch_ind=\([0-9]*\).*/\1/p' "$SCRATCH/$c.log")
if ! grep -q "vknegotiate v2: ok" "$SCRATCH/$c.log" || [ -z "$passes" ] || [ "$passes" -gt 2 ]; then
	rm -rf "$SCRATCH"
	echo "  FAIL: $c: a frame of ten blur columns on paraLLEl-GS is ${passes:-no} render passes"
	exit 1
fi
echo "  a buffer blurred in place a column at a time: $passes render passes a frame on paraLLEl-GS"

# A palette drawn into a buffer one page wide, whose page a wider buffer
# drawn every frame takes without drawing over the palette: an indexed
# read through the palette gets it, on both renderers, and still after a
# state saved by one is loaded. The palette's page is carried into the
# wider buffer, and a buffer made over a loaded state's memory starts
# from that memory.
c=palette_engulfed
"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c
for renderer in Vulkan paraLLEl-GS; do
	if ! VN_EXPECT_RUN=40404040,c0c0c0c0,58585858,d8d8d8d8 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER=$renderer \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
		rm -rf "$SCRATCH"
		echo "  FAIL: $c, $renderer"
		exit 1
	fi
done

# A texture based at a block inside a page of a buffer, read within that
# page: the buffer's texels from that block's place, on both renderers.
c=block_offset_read
"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c
for renderer in Vulkan paraLLEl-GS; do
	if ! VN_EXPECT_RUN=00112233,00445566 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER=$renderer \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
		rm -rf "$SCRATCH"
		echo "  FAIL: $c, $renderer"
		exit 1
	fi
done

# A page a wider buffer takes from a narrower one, read as a texture by
# its alpha after the wider buffer's draws masked alpha: the narrower
# buffer's alpha, on both renderers.
c=engulfed_alpha
"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c
for renderer in Vulkan paraLLEl-GS; do
	if ! VN_EXPECT_RUN=80102030,2004080c VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER=$renderer \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
		rm -rf "$SCRATCH"
		echo "  FAIL: $c, $renderer"
		exit 1
	fi
done

# A palette read through with the linear filter, uploaded or drawn by the
# GPU into a buffer; a palette drawn as a shade across its words: each
# entry its native pixel's value, on both renderers, native and at 4x.
for c in palette_bilinear palette_bilinear_drawn palette_shaded; do
	case $c in
		palette_shaded) expect=800f0f0f,801e1e1e,802d2d2d,803c3c3c ;;
		*)              expect=10101010,30303030,50505050,70707070 ;;
	esac
	"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c
	for scale in 1 4; do
		for renderer in Vulkan paraLLEl-GS; do
			if ! VN_SCALE=$scale VN_EXPECT_RUN=$expect VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER=$renderer \
					timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
				rm -rf "$SCRATCH"
				echo "  FAIL: $c, $renderer at ${scale}x"
				exit 1
			fi
		done
	done
done

# The engulfed palette again at 4x: its pages taken, and a savestate's
# round trip, at scale.
c=palette_engulfed
for renderer in Vulkan paraLLEl-GS; do
	if ! VN_SCALE=4 VN_EXPECT_RUN=40404040,c0c0c0c0,58585858,d8d8d8d8 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER=$renderer \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
		rm -rf "$SCRATCH"
		echo "  FAIL: $c, $renderer at 4x"
		exit 1
	fi
done

# Destination alpha a clear wrote and a draw wrote, read back and read by
# a blend: the same alpha either way, on both renderers.
"$SCRATCH/swdraw" --bios "$SCRATCH/dest_alpha.bin" dest_alpha
for renderer in Vulkan paraLLEl-GS; do
	if ! VN_EXPECT_RUN=5a000000,0000005a VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/dest_alpha.bin" VN_RENDERER=$renderer \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
		rm -rf "$SCRATCH"
		echo "  FAIL: destination alpha, $renderer"
		exit 1
	fi
done

# A device whose utility pipelines cannot be built (the core's
# LRPS2_TEST_VK_UTILITY_FAIL hook): lost at their first use, and the GS
# reopens it. When no device can be made again the GS stops - the
# frontend is told, frames go on as dupes, a savestate is refused and the
# core tears down - rather than drawing with no device; when only the
# first device fails, the second one carries on presenting.
for fail in always first; do
	status=0
	LRPS2_TEST_VK_UTILITY_FAIL=$fail VN_VERBOSE=1 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/dest_alpha.bin" \
		timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SCRATCH/lost_$fail.log" 2>&1 || status=$?
	images=$(sed -n 's/.* \([0-9]*\) as images$/\1/p' "$SCRATCH/lost_$fail.log")
	stopped=$(grep -c "emulation has stopped" "$SCRATCH/lost_$fail.log") || true
	lost=$(grep -c "the device is lost" "$SCRATCH/lost_$fail.log") || true
	if [ $status != 0 ] || [ "${lost:-0}" = 0 ] ||
			{ [ $fail = always ] && { [ "$stopped" = 0 ] || [ "${images:-x}" != 0 ]; }; } ||
			{ [ $fail = first ] && { [ "$stopped" != 0 ] || [ "${images:-0}" = 0 ]; }; }; then
		cat "$SCRATCH/lost_$fail.log"
		rm -rf "$SCRATCH"
		echo "  FAIL: utility pipelines failing ($fail): exit $status, ${images:-no} images, stopped $stopped"
		exit 1
	fi
	echo "  utility pipelines failing ($fail): device lost, $([ $fail = always ] && echo "GS stopped cleanly" || echo "reopened, ${images} images")"
done
# The same in the Unsynchronized download mode, where the EE thread reads
# GS memory through the GS's table itself (readback_t4hh's local to host
# transfers): the GS still stops cleanly. Run against a ThreadSanitizer
# core, the table cleared under it reports nothing.
"$SCRATCH/swdraw" --bios "$SCRATCH/readback_t4hh.bin" readback_t4hh
if ! LRPS2_TEST_VK_UTILITY_FAIL=always VN_HW_DOWNLOAD=Unsynchronized VN_IDLE_BIOS=1 \
		LRPS2_BIOS="$SCRATCH/readback_t4hh.bin" timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 \
		> "$SCRATCH/lost_unsync.log" 2>&1 || ! grep -q "emulation has stopped" "$SCRATCH/lost_unsync.log"; then
	cat "$SCRATCH/lost_unsync.log"
	rm -rf "$SCRATCH"
	echo "  FAIL: utility pipelines failing, Unsynchronized downloads"
	exit 1
fi
echo "  utility pipelines failing, Unsynchronized downloads: GS stopped cleanly"

# 20000 copies in one packet with nothing to end the submission: the
# batches of copies stay within what one holds.
"$SCRATCH/swdraw" --bios "$SCRATCH/many_copies.bin" many_copies
for renderer in Vulkan paraLLEl-GS; do
	if ! VN_EXPECT_RUN=78563412 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/many_copies.bin" VN_RENDERER=$renderer \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
		rm -rf "$SCRATCH"
		echo "  FAIL: many copies, $renderer"
		exit 1
	fi
done

# An 8x8 upload in one IMAGE packet, which the renderer takes from the
# packet as it lies, the same in two packets, and in two with a palette
# load from the block between them, which has the first part written
# before it -- cut between pixels, and through one -- and a 4-bit one cut
# between the rows a thread writes together: the blocks hold the data
# every way, on both renderers. Host memory starts poisoned, so a part
# that reads data it did not copy shows.
for c in upload_whole:00123456 upload_split:00123456 upload_clut_between:00123456 \
		upload_cut_pixel:00123456 upload_t4_pairs:55555555,aaaaaaaa; do
	run=${c#*:}
	c=${c%%:*}
	"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c
	for renderer in Vulkan paraLLEl-GS; do
		if ! VN_POISON_MEMORY=1 VN_EXPECT_RUN=$run VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER=$renderer \
				timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
			rm -rf "$SCRATCH"
			echo "  FAIL: $c, $renderer"
			exit 1
		fi
	done
done

# 64 points, one on each pixel of a block, read back: the block holds
# the colour on both renderers.
"$SCRATCH/swdraw" --bios "$SCRATCH/points.bin" points
for renderer in Vulkan paraLLEl-GS; do
	if ! VN_EXPECT_RUN=78563412 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/points.bin" VN_RENDERER=$renderer \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
		rm -rf "$SCRATCH"
		echo "  FAIL: points, $renderer"
		exit 1
	fi
done

# A draw that a state load sends the guest back before, after an XYOFFSET
# change the load undoes: drawn again with the offset the state holds.
# paraLLEl-GS only, as for copy_then_upload.
"$SCRATCH/swdraw" --bios "$SCRATCH/offset_reload.bin" offset_reload
if ! VN_FRAMES=60 VN_EXPECT_RUN=78563412 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/offset_reload.bin" VN_RENDERER=paraLLEl-GS \
		timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
	rm -rf "$SCRATCH"
	echo "  FAIL: offset after a load, paraLLEl-GS"
	exit 1
fi

# A draw into the last page of the GS memory that wraps to the first, and
# a texture read of the first with no TEXFLUSH between: the read sees the
# draw. paraLLEl-GS only.
"$SCRATCH/swdraw" --bios "$SCRATCH/vram_wrap_read.bin" vram_wrap_read
if ! VN_EXPECT_RUN=3c2b1a09 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/vram_wrap_read.bin" VN_RENDERER=paraLLEl-GS \
		timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
	rm -rf "$SCRATCH"
	echo "  FAIL: texture read of a wrapped draw, paraLLEl-GS"
	exit 1
fi

# A state saved after the guest mapped the scratchpad with a TLB entry,
# loaded before this run's guest has mapped it - before the first
# retro_run, and after one - as a frontend loading a state at start does:
# the stores the guest makes through the entry after the load reach the
# scratchpad.
"$SCRATCH/swdraw" --bios "$SCRATCH/tlb_store.bin" tlb_store
if ! VN_FRAMES=25 VN_SAVE_STATE=25:"$SCRATCH/tlb_store.state" VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/tlb_store.bin" \
		timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SCRATCH/tlb_save.log" 2>&1; then
	cat "$SCRATCH/tlb_save.log"
	rm -rf "$SCRATCH"
	echo "  FAIL: TLB-mapped stores, saving the state"
	exit 1
fi
for after in 0 1; do
	if ! VN_LOAD_AFTER=$after VN_LOAD_STATE="$SCRATCH/tlb_store.state" VN_EXPECT_RUN=5a5aa5a5 VN_FRAMES=80 \
			VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/tlb_store.bin" timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
		rm -rf "$SCRATCH"
		echo "  FAIL: TLB-mapped stores after a state loaded after $after retro_run(s)"
		exit 1
	fi
done
echo "  a state loaded before the guest mapped its TLB: the mappings are the state's"

# A state for disk loaded in a new session, the GS memory holding a picture
# the game does not draw again: the frame after the load is that picture,
# from GS memory, where the hardware renderer had no target for it and
# handed the frontend dupes until the game drew.
"$SCRATCH/swdraw" --bios "$SCRATCH/depth_states.bin" depth_states
VN_HASH_IMAGE=1 VN_FRAMES=41 VN_SAVE_STATE=40:"$SCRATCH/still.state" VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/depth_states.bin" \
	VN_RENDERER=Vulkan timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SCRATCH/still_save.log" 2>&1
VN_HASH_IMAGE=1 VN_FRAMES=1 VN_LOAD_STATE="$SCRATCH/still.state" VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/depth_states.bin" \
	VN_RENDERER=Vulkan timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SCRATCH/still_load.log" 2>&1
saved=$(sed -n 's/.*image: .*hash \([0-9a-f]*\)$/\1/p' "$SCRATCH/still_save.log")
loaded=$(sed -n 's/.*image: .*hash \([0-9a-f]*\)$/\1/p' "$SCRATCH/still_load.log")
if [ -z "$saved" ] || [ "$saved" != "$loaded" ]; then
	grep -E "frames run|FAIL" "$SCRATCH/still_save.log" "$SCRATCH/still_load.log"
	rm -rf "$SCRATCH"
	echo "  FAIL: the frame after a state loaded in a new session is not its picture (${loaded:-none}, not ${saved:-none})"
	exit 1
fi
echo "  a state loaded in a new session: its picture the frame after, from GS memory"

# Palettes drawn into a page with two lines and loaded as a CLUT straight
# after, as palette effects do: four whose lines all name one texel and
# two that read along a row (clut_lines), against the two alone
# (clut_lines_ramps). paraLLEl-GS takes each palette from the lines'
# source, so the four add no render passes (indirect dispatches) and no
# barriers to a frame, and the sprites they colour are the software
# renderer's.
calls() { sed -n 's/.*run 40: calls.* '"$2"'=\([0-9]*\).*/\1/p' "$1"; }
for c in clut_lines clut_lines_ramps; do
	"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c
	VN_COUNT_CALLS=1 VN_FRAMES=40 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER=paraLLEl-GS \
		timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SCRATCH/$c.log" 2>&1 || true
done
for k in dispatch_ind barrier; do
	all=$(calls "$SCRATCH/clut_lines.log" $k); ramps=$(calls "$SCRATCH/clut_lines_ramps.log" $k)
	if [ -z "$all" ] || [ -z "$ramps" ] || [ "$all" -gt "$ramps" ]; then
		rm -rf "$SCRATCH"
		echo "  FAIL: palettes drawn and loaded at once, paraLLEl-GS: ${all:-none} $k a frame, ${ramps:-none} without the one-texel ones"
		exit 1
	fi
done
pgs=$(VN_HASH_RGB=1 VN_HASH_IMAGE=1 VN_FRAMES=40 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/clut_lines.bin" \
	VN_RENDERER=paraLLEl-GS timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 |
	sed -n 's/.*image: .*, hash \([0-9a-f]*\).*/\1/p') || true
sw=$(VN_HASH_RGB=1 VN_HASH_IMAGE=1 VN_FRAMES=40 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/clut_lines.bin" \
	VN_RENDERER="Software (HW)" timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 |
	sed -n 's/.*image: .*, hash \([0-9a-f]*\).*/\1/p') || true
if [ -z "$pgs" ] || [ "$pgs" != "$sw" ]; then
	rm -rf "$SCRATCH"
	echo "  FAIL: palettes drawn and loaded at once, paraLLEl-GS ${pgs:-none}, software renderer ${sw:-none}"
	exit 1
fi
echo "  palettes drawn and loaded at once: no render pass of their own, the software renderer's colours"

# A frame's render passes bind their textures from one descriptor set a
# pool, each pass a range of it: a steady frame allocates no set, where
# a set a pass charged a driver that backs every set with its layout's
# whole capacity a megabyte a pass.
sets=$(calls "$SCRATCH/clut_lines.log" descsets); passes=$(calls "$SCRATCH/clut_lines.log" dispatch_ind)
if [ -z "$passes" ] || [ "$passes" -lt 1 ] || [ -n "$sets" ]; then
	rm -rf "$SCRATCH"
	echo "  FAIL: a steady frame on paraLLEl-GS allocates ${sets:-no} descriptor sets for ${passes:-no} indirect dispatches"
	exit 1
fi
echo "  a steady frame allocates no descriptor set"

# The same with the lines' coordinates stepping at other rates
# (clut_scales): each entry is the texel the line put there, so every
# sprite is the software renderer's, and only the palette whose lines
# stop short of the eighth pixel adds a render pass (two indirect
# dispatches) to the ramps' frame.
"$SCRATCH/swdraw" --bios "$SCRATCH/clut_scales.bin" clut_scales
VN_COUNT_CALLS=1 VN_FRAMES=40 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/clut_scales.bin" VN_RENDERER=paraLLEl-GS \
	timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SCRATCH/clut_scales.log" 2>&1 || true
scales=$(calls "$SCRATCH/clut_scales.log" dispatch_ind); ramps=$(calls "$SCRATCH/clut_lines_ramps.log" dispatch_ind)
if [ -z "$scales" ] || [ -z "$ramps" ] || [ "$scales" -gt $((ramps + 2)) ]; then
	rm -rf "$SCRATCH"
	echo "  FAIL: palettes at other steps, paraLLEl-GS: ${scales:-none} indirect dispatches a frame, ${ramps:-none} for the ramps alone"
	exit 1
fi
pgs=$(VN_HASH_RGB=1 VN_HASH_IMAGE=1 VN_FRAMES=40 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/clut_scales.bin" \
	VN_RENDERER=paraLLEl-GS timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 |
	sed -n 's/.*image: .*, hash \([0-9a-f]*\).*/\1/p') || true
sw=$(VN_HASH_RGB=1 VN_HASH_IMAGE=1 VN_FRAMES=40 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/clut_scales.bin" \
	VN_RENDERER="Software (HW)" timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 |
	sed -n 's/.*image: .*, hash \([0-9a-f]*\).*/\1/p') || true
if [ -z "$pgs" ] || [ "$pgs" != "$sw" ]; then
	rm -rf "$SCRATCH"
	echo "  FAIL: palettes at other steps, paraLLEl-GS ${pgs:-none}, software renderer ${sw:-none}"
	exit 1
fi
echo "  palettes at other steps: each entry the texel its line put there, the software renderer's colours"

# The software renderer on the Vulkan device, which reads its output
# straight into the texture's upload: a display that ends inside a row of
# blocks (frame_low_odd) shows the first 445 lines of the one that does
# not (frame_low), natively and at 2x.
for c in frame_low frame_low_odd; do
	"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c
done
for scale in 1 2; do
	rows=$((445 * scale))
	whole=$(VN_SCALE=$scale VN_HASH_ROWS=$rows VN_HASH_IMAGE=1 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/frame_low.bin" \
		VN_RENDERER="Software (HW)" timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 |
		sed -n 's/.*image: .*, hash \([0-9a-f]*\).*/\1/p') || true
	odd=$(VN_SCALE=$scale VN_HASH_IMAGE=1 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/frame_low_odd.bin" \
		VN_RENDERER="Software (HW)" timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 |
		sed -n 's/.*image: .*, hash \([0-9a-f]*\).*/\1/p') || true
	if [ -z "$whole" ] || [ "$whole" != "$odd" ]; then
		rm -rf "$SCRATCH"
		echo "  FAIL: software renderer output, ${scale}x: ${odd:-none}, not ${whole:-none}"
		exit 1
	fi
	echo "  software renderer output, ${scale}x: a display ending inside a block row shows what the other does"
done

# A mipmapped texture read at a constant LOD by Gouraud triangles
# (mip_shaded): the software renderer's picture is the hardware
# renderers', on one rasterizer and on four. Its setup once kept the
# colour steps in the slot holding the level's clamp, and the texels it
# fetched came from past the level.
c=mip_shaded
"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c
hash_of() { VN_HASH_RGB=1 VN_HASH_IMAGE=1 VN_FRAMES=60 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER="$1" VN_OPTIONS="$2" \
	timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 2>/dev/null | sed -n 's/.*image: .*, hash \([0-9a-f]*\).*/\1/p'; }
vk=$(hash_of Vulkan ""); pgs=$(hash_of paraLLEl-GS ""); sw1=$(hash_of "Software (HW)" "pcsx2_sw_renderer_threads=0"); sw4=$(hash_of "Software (HW)" "pcsx2_sw_renderer_threads=3")
if [ -z "$vk" ] || [ "$vk" != "$pgs" ] || [ "$vk" != "$sw1" ] || [ "$vk" != "$sw4" ]; then
	rm -rf "$SCRATCH"
	echo "  FAIL: $c: Vulkan ${vk:-none}, paraLLEl-GS ${pgs:-none}, software on one rasterizer ${sw1:-none}, on four ${sw4:-none}"
	exit 1
fi
echo "  a mipmapped texture under shaded triangles: the same picture on every renderer"

# Sixteen sprites a frame reading two textures in turn (texture_alternate)
# on the Vulkan renderer: the descriptor sets a frame allocates are the
# bindings it has (the two textures, the target, the present), not one a
# draw. The heap is poisoned: the table those sets are kept in was once
# left as the heap had it, and whether it worked depended on what that
# was.
c=texture_alternate
"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c
VN_POISON_ALLOCS=1 VN_COUNT_CALLS=1 VN_FRAMES=40 VN_EXPECT_RUN=80102030,80405060 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER=Vulkan \
	timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SCRATCH/$c.log" 2>&1 || true
sets=$(calls "$SCRATCH/$c.log" descsets); draws=$(calls "$SCRATCH/$c.log" draw)
if ! grep -q "vknegotiate v2: ok" "$SCRATCH/$c.log" || [ -z "$draws" ] || [ "$draws" -lt 16 ] || [ "${sets:-0}" -gt 8 ]; then
	rm -rf "$SCRATCH"
	echo "  FAIL: $c: a frame of ${draws:-no} draws over two textures allocates ${sets:-no} descriptor sets on Vulkan"
	exit 1
fi
echo "  two textures drawn in turn: ${sets:-0} descriptor sets a frame for $draws draws"

# Sixteen sprites a frame reading a 16x16 texture whose TEX0 says 512x64
# at a stride of 64 pixels (texture_wide_stride), on paraLLEl-GS: the
# texture goes to sampler feedback, which uploads the 16x16 read, not the
# 512x64 at that stride, pages that run into the frame drawn to (upstream
# 3a66c19). The frame's compute work was 2610 workgroups, now about 560.
c=texture_wide_stride
"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c
VN_COUNT_CALLS=1 VN_FRAMES=40 VN_EXPECT_RUN=80102030 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER=paraLLEl-GS \
	timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SCRATCH/$c.log" 2>&1 || true
groups=$(calls "$SCRATCH/$c.log" groups)
if ! grep -q "vknegotiate v2: ok" "$SCRATCH/$c.log" || [ -z "$groups" ] || [ "$groups" -gt 1200 ]; then
	rm -rf "$SCRATCH"
	echo "  FAIL: $c: a frame reading 16x16 of a texture said 512x64 at a 64-pixel stride takes ${groups:-no} workgroups on paraLLEl-GS"
	exit 1
fi
echo "  a texture larger than its stride: $groups workgroups a frame, the region read"

# A texture streamed every frame in uploads larger than a staging block
# and read through a region clamp neither side of which is a power of
# two (stream_clamped), on paraLLEl-GS: a steady frame makes no image and
# no buffer. The texture's image comes back from the slab for the next
# of its size, the upload's staging block from the pool for the next
# upload that fits it, and the scratch buffer a frame's passes fill from
# the ones set aside once the GPU is done with them.
c=stream_clamped
"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c
VN_COUNT_CALLS=1 VN_FRAMES=40 VN_EXPECT_RUN=80402010 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER=paraLLEl-GS \
	timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SCRATCH/$c.log" 2>&1 || true
images=$(calls "$SCRATCH/$c.log" mkimage); bufs=$(calls "$SCRATCH/$c.log" mkbuffer); passes=$(calls "$SCRATCH/$c.log" dispatch_ind)
if ! grep -q "vknegotiate v2: ok" "$SCRATCH/$c.log" || [ -z "$passes" ] || [ -n "$images" ] || [ -n "$bufs" ]; then
	rm -rf "$SCRATCH"
	echo "  FAIL: $c: a steady frame on paraLLEl-GS makes ${images:-no} images and ${bufs:-no} buffers for ${passes:-no} render passes"
	exit 1
fi
echo "  a texture streamed and read every frame: no image or buffer made a frame"

# A texture streamed and drawn every frame (stream_ct32) on paraLLEl-GS:
# once the pipelines it builds ahead are built - only those its draws
# look up - the heap stays where it is (Linux, glibc). A super-sampling
# rate set while they are being built has its own built ahead instead.
"$SCRATCH/swdraw" --bios "$SCRATCH/stream_ct32.bin" stream_ct32
if ! VN_HEAP_FLAT=300 VN_FRAMES=6000 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/stream_ct32.bin" VN_RENDERER=paraLLEl-GS \
		timeout 1800 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
	rm -rf "$SCRATCH"
	echo "  FAIL: heap after the pipelines built ahead, paraLLEl-GS"
	exit 1
fi
if ! VN_OPTIONS_AT="30:pcsx2_pgs_ssaa=4x SSAA (ordered, can high-res)" VN_FRAMES=90 VN_IDLE_BIOS=1 \
		LRPS2_BIOS="$SCRATCH/stream_ct32.bin" VN_RENDERER=paraLLEl-GS timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
	rm -rf "$SCRATCH"
	echo "  FAIL: super-sampling rate set while pipelines are built ahead, paraLLEl-GS"
	exit 1
fi
echo "  pipelines built ahead: the heap stays flat after, and a rate set meanwhile has its own"

# The attribute scratches gone through every frame (64 KiB buffers): the
# full ones set aside and taken back once the GPU is done with them, and
# the state at the end the 32 MiB run's but for the
# sections any two runs differ in ("Gif" to "GIFdma", "cdvd" to "deci2").
for sz in 0 65536; do
	mkdir -p "$SCRATCH/attr.$sz"
	if ! env $( [ $sz = 0 ] || echo LRPS2_TEST_PGS_ATTRIBUTE_SCRATCH=$sz ) VN_FRAMES=240 \
			VN_DUMP_STATE="$SCRATCH/attr.$sz.state" VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/stream_ct32.bin" \
			VN_RENDERER=paraLLEl-GS timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH/attr.$sz" v2 > "$SCRATCH/attr.$sz.log" 2>&1; then
		tail -n 20 "$SCRATCH/attr.$sz.log"
		rm -rf "$SCRATCH"
		echo "  FAIL: attribute scratches of $sz bytes, paraLLEl-GS"
		exit 1
	fi
done
f="$SCRATCH/attr.0.state"
attr_tag() { grep -abo "$2" "$1" | head -n 1 | cut -d: -f1; }
g0=$(attr_tag "$f" Gif); g1=$(attr_tag "$f" GIFdma); c0=$(attr_tag "$f" cdvd); c1=$(attr_tag "$f" deci2)
n=$(cmp -l "$f" "$SCRATCH/attr.65536.state" 2>/dev/null | awk -v g0="$g0" -v g1="$g1" -v c0="$c0" -v c1="$c1" \
	'{ o = $1 - 1; if (!((o >= g0 && o < g1) || (o >= c0 && o < c1))) n++ } END { print n + 0 }')
if [ -z "$g0" ] || [ -z "$c0" ] || [ "$(wc -c < "$f")" != "$(wc -c < "$SCRATCH/attr.65536.state")" ] || [ "$n" != 0 ]; then
	rm -rf "$SCRATCH"
	echo "  FAIL: attribute scratches gone through every frame end in another state (${n:-?} bytes)"
	exit 1
fi
rm -rf "$SCRATCH/attr.0" "$SCRATCH/attr.65536" "$SCRATCH"/attr.*.state
echo "  attribute scratches gone through every frame: buffers taken back, the same state"

# The core's own allocations while it plays (Linux, glibc): every one is
# a bug (AGENTS.md, "No allocation mid-game"), and none may be added. Each
# case is played from its first retro_run on each renderer, and what the
# core allocates on any thread - the build-ahead threads too, which
# allocate nothing, so the count does not hang on when they run - not the
# driver while the core records, not this frontend, must stay at or under
# what it was: a commit that removes one lowers its number here. Over it, the sites are named (resolve them with
# addr2line -f -C -e <core> <offset>).
ALLOC_CEILINGS="
Vulkan stream_ct32 0
Vulkan depth_states 0
Vulkan mip_tw8 0
Vulkan dest_alpha 0
Vulkan aa1_line 0
Vulkan culled_strip 0
Vulkan culled_fan 0
Vulkan many_sprites 0
Vulkan upload_split 0
paraLLEl-GS stream_ct32 0
paraLLEl-GS depth_states 0
paraLLEl-GS mip_tw8 0
paraLLEl-GS dest_alpha 0
paraLLEl-GS aa1_line 0
paraLLEl-GS culled_strip 0
paraLLEl-GS culled_fan 0
paraLLEl-GS many_sprites 0
paraLLEl-GS upload_split 0
Software_(HW) stream_ct32 0
Software_(HW) depth_states 0
Software_(HW) mip_tw8 0
Software_(HW) dest_alpha 0
Software_(HW) aa1_line 0
Software_(HW) culled_strip 0
Software_(HW) culled_fan 0
Software_(HW) many_sprites 0
Software_(HW) upload_split 0
paraLLEl-GS long_block 0
paraLLEl-GS vu_program 0
paraLLEl-GS vif_unpack 0
Vulkan draw_once 0 runahead
paraLLEl-GS draw_once 0 runahead
Software_(HW) draw_once 0 runahead
paraLLEl-GS scan_field 0
paraLLEl-GS scan_alp 0
paraLLEl-GS scan_field 0 runahead
paraLLEl-GS t4_many_palettes 0
paraLLEl-GS t4_small_palettes 0
paraLLEl-GS t4_palettes_rewrite 0
paraLLEl-GS many_textures_loop 0
paraLLEl-GS readback_parts 0
paraLLEl-GS date_no_depth_full 0
paraLLEl-GS upload_split_loop 0
Vulkan palette_bilinear 0
Vulkan t4_from_target 0
Software_(HW) display_wide 0
Software_(HW) display_large 0
paraLLEl-GS many_textures_loop 0 runahead
paraLLEl-GS stream_ct32 0 long
paraLLEl-GS gif_nloop_past_data 0 runahead
Vulkan draw_once 0 loads
paraLLEl-GS draw_once 0 loads
Software_(HW) draw_once 0 loads"
for c in stream_ct32 depth_states mip_tw8 dest_alpha aa1_line culled_strip culled_fan many_sprites upload_split long_block vu_program vif_unpack draw_once scan_field scan_alp \
         t4_many_palettes t4_small_palettes t4_palettes_rewrite many_textures_loop readback_parts date_no_depth_full \
         upload_split_loop palette_bilinear t4_from_target display_wide display_large gif_nloop_past_data; do
	"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c > /dev/null
done
# The rows run side by side (VN_JOBS at a time, the processors by
# default), each in a directory of its own, and are judged in order.
cat > "$SCRATCH/alloc_row.sh" <<'ROW'
# $1 row, $2 renderer (_ for spaces), $3 case, $4 how ("runahead": a
# state saved and loaded around every frame, for more frames than the
# device reserves retired present textures for; "loads": the same with
# states for disk, loaded behind the rollback copy; "long": 600 frames,
# past what fills a 32 MiB scratch once)
renderer=$(echo "$2" | tr _ ' ')
rm -rf "$SCRATCH/alloc$1" && mkdir -p "$SCRATCH/alloc$1"
RA=
FR=60
[ "$4" = runahead ] && RA=VN_RUNAHEAD=1 && FR=100
[ "$4" = loads ] && RA=VN_LOADS=1 && FR=100
[ "$4" = long ] && FR=600
env $RA VN_COUNT_ALLOCS=1 VN_FRAMES=$FR VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$3.bin" VN_RENDERER="$renderer" \
	timeout 600 "$DIR/vknegotiate" "$CORE" "$SCRATCH/alloc$1" v2 > "$SCRATCH/alloc$1.log" 2>&1
echo $? > "$SCRATCH/alloc$1.rc"
rm -rf "$SCRATCH/alloc$1"
ROW
JOBS=${VN_JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}
echo "$ALLOC_CEILINGS" | awk 'NF { print NR, $1, $2, ($4 == "" ? "-" : $4) }' \
	| SCRATCH="$SCRATCH" DIR="$DIR" CORE="$CORE" xargs -P "$JOBS" -L 1 sh "$SCRATCH/alloc_row.sh"
echo "$ALLOC_CEILINGS" | awk 'NF { print NR, $0 }' | while read i r c most how; do
	renderer=$(echo "$r" | tr _ ' ')
	# (a run that failed counted nothing: that is the row failing, not
	# a platform where nothing is counted)
	if [ "$(cat "$SCRATCH/alloc$i.rc")" != 0 ]; then
		grep -v "Unknown video format" "$SCRATCH/alloc$i.log" | tail -n 5
		echo "  FAIL: $c on $renderer${how:+ ($how)}: the run failed"
		exit 1
	fi
	n=$(sed -n 's/.*allocations: \([0-9]*\) by the core during play.*/\1/p' "$SCRATCH/alloc$i.log")
	if [ -z "$n" ]; then
		echo "  allocations during play: not counted here (glibc on Linux only)"
		exit 2
	fi
	# (the build-ahead threads count like any other, and allocate nothing
	# from the core's loading on: their storage is made with them, so
	# when they run never changes the count)
	b=$(sed -n 's/.*allocations: \([0-9]*\) by the build-ahead threads.*/\1/p' "$SCRATCH/alloc$i.log")
	if [ "${b:-x}" != 0 ]; then
		echo "  FAIL: $c on $renderer: the build-ahead threads allocate ${b:-an unknown number of} times"
		exit 1
	fi
	if [ "$n" -gt "$most" ]; then
		grep "allocation site" "$SCRATCH/alloc$i.log" | sort -t: -k3 -n -r | head -n 20
		echo "  FAIL: $c on $renderer: the core allocates $n times during play, $most before"
		exit 1
	fi
	[ "$n" -lt "$most" ] && echo "  $c on $renderer: $n allocations during play, under the $most here: lower it"
	true
done
case $? in
	0) echo "  allocations during play: none more than before, twenty-seven cases in fifty-three rows on three renderers, six with runahead, three with loads, one long" ;;
	1) rm -rf "$SCRATCH"; exit 1 ;;
esac

# paraLLEl-GS keeps, for each page, the textures read from it in lists
# whose room is made at init, and none grows (the cases above): a full
# list of those cached past the pass gives up its oldest, one of the
# pass's short-term ones leaves the page to forget them all when it is
# written. t4_palettes_rewrite writes such a page and draws the last of
# its 48 textures again: it reads what was written. t4_small_palettes
# with a page's room of 2 (LRPS2_TEST_PGS_PAGE_TEXTURES) gives textures
# up and ends in the state it does with room for all of them.
pt_run()
{
	rm -rf "$SCRATCH/pt" && mkdir -p "$SCRATCH/pt"
	env $3 VN_VERBOSE=1 VN_FRAMES=30 VN_DUMP_STATE="$SCRATCH/$1.state" VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$2.bin" \
		VN_RENDERER=paraLLEl-GS timeout 600 "$DIR/vknegotiate" "$CORE" "$SCRATCH/pt" v2 > "$SCRATCH/$1.log" 2>&1
}
pt_fail() { rm -rf "$SCRATCH"; echo "  FAIL: paraLLEl-GS page lists: $1"; exit 1; }
pt_run pt_rewrite t4_palettes_rewrite VN_EXPECT_RUN=80bbad5f || pt_fail "t4_palettes_rewrite reads what the page held, not what was written"
n=$(sed -n "s/.* \([0-9]*\) writes forgot a pass's short-term textures.*/\1/p" "$SCRATCH/pt_rewrite.log")
[ -n "$n" ] && [ "$n" -gt 0 ] || pt_fail "t4_palettes_rewrite: no write forgot the pass's short-term textures"
pt_run pt_small t4_small_palettes || pt_fail "t4_small_palettes did not run"
pt_run pt_room2 t4_small_palettes LRPS2_TEST_PGS_PAGE_TEXTURES=2 || pt_fail "t4_small_palettes, room 2, did not run"
n=$(sed -n "s/.*Page tracker: \([0-9]*\) textures given up.*/\1/p" "$SCRATCH/pt_room2.log")
[ -n "$n" ] && [ "$n" -gt 0 ] || pt_fail "t4_small_palettes, room 2: no texture was given up"
# (the same state but in "Gif" up to "GIFdma" and "cdvd" up to "deci2",
# which differ between any two runs)
f="$SCRATCH/pt_small.state"
tag() { grep -abo "$1" "$f" | head -n 1 | cut -d: -f1; }
g0=$(tag Gif); g1=$(tag GIFdma); c0=$(tag cdvd); c1=$(tag deci2)
n=$(cmp -l "$f" "$SCRATCH/pt_room2.state" | awk -v g0=$g0 -v g1=$g1 -v c0=$c0 -v c1=$c1 \
	'{ o = $1 - 1; if (!((o >= g0 && o < g1) || (o >= c0 && o < c1))) n++ } END { print n + 0 }') || true
if [ -z "$g0" ] || [ -z "$c1" ] || [ "$(wc -c < "$f")" != "$(wc -c < "$SCRATCH/pt_room2.state")" ] || [ "$n" != 0 ]; then
	pt_fail "t4_small_palettes ends in another state with a page's room of 2 (${n:-?} bytes)"
fi
echo "  paraLLEl-GS page lists: a write past a full short-term list forgets the pass's, a full list gives up its oldest, the state the same"

# A transfer that comes in parts goes straight into paraLLEl-GS's upload
# ring, which its copies read: upload_split_loop, two packets a transfer
# for 120 frames, gathers them all there; in a ring of 1024 bytes (four
# transfers' room, LRPS2_TEST_PGS_UPLOAD_RING) the rooms the GPU is done
# with are taken again; in one of 128, too small, the transfers go
# through the payload buffer as before. Each holds the block it uploads.
ur_run()
{
	rm -rf "$SCRATCH/ur" && mkdir -p "$SCRATCH/ur"
	env $2 VN_VERBOSE=1 VN_FRAMES=120 VN_EXPECT_RUN=00123456 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/upload_split_loop.bin" \
		VN_RENDERER=paraLLEl-GS timeout 600 "$DIR/vknegotiate" "$CORE" "$SCRATCH/ur" v2 > "$SCRATCH/$1.log" 2>&1 \
		|| { rm -rf "$SCRATCH"; echo "  FAIL: paraLLEl-GS upload ring: $1 does not hold the uploaded block"; exit 1; }
}
ur_count() { sed -n "s/.*Uploads: \([0-9]*\) gathered in the upload ring, \([0-9]*\) without room.*/\1 \2/p" "$SCRATCH/$1.log"; }
ur_run ur_default
ur_run ur_1024 LRPS2_TEST_PGS_UPLOAD_RING=1024
ur_run ur_128 LRPS2_TEST_PGS_UPLOAD_RING=128
read -r ur_d ur_dn <<EOF
$(ur_count ur_default)
EOF
read -r ur_s ur_sn <<EOF
$(ur_count ur_1024)
EOF
read -r ur_t ur_tn <<EOF
$(ur_count ur_128)
EOF
if [ "${ur_d:-0}" -lt 100 ] || [ "${ur_dn:-x}" != 0 ] || [ "${ur_s:-0}" -lt 100 ] || [ "${ur_t:-x}" != 0 ] || [ "${ur_tn:-0}" -lt 100 ]; then
	rm -rf "$SCRATCH"
	echo "  FAIL: paraLLEl-GS upload ring: gathered, without room: '$(ur_count ur_default)', '$(ur_count ur_1024)' in 1024 bytes, '$(ur_count ur_128)' in 128"
	exit 1
fi
echo "  paraLLEl-GS upload ring: $ur_d transfers in parts gathered there, as many in four transfers' room, none in a ring too small"

# The software renderer's functions for the keys a session drew with are
# made before the next one's first frame (the keys kept in the cache
# folder, AGENTS.md "Never compile on the draw path"): a case run again
# generates none as a draw first needs it, and draws the same picture.
for c in stream_ct32 aa1_line; do
	rm -rf "$SCRATCH/swkeys" && mkdir -p "$SCRATCH/swkeys"
	for run in 1 2; do
		VN_VERBOSE=1 VN_FRAMES=30 VN_HASH_IMAGE=1 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER="Software (HW)" \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH/swkeys" v2 > "$SCRATCH/swkeys$run.log" 2>&1 || true
	done
	made=$(sed -n 's/.*Software renderer: \([0-9]*\) functions made ahead, \([0-9]*\) as a draw.*/\1 \2/p' "$SCRATCH/swkeys2.log" | head -n 1)
	h1=$(sed -n 's/.*image: .*, hash \([0-9a-f]*\).*/\1/p' "$SCRATCH/swkeys1.log" | tail -n 1)
	h2=$(sed -n 's/.*image: .*, hash \([0-9a-f]*\).*/\1/p' "$SCRATCH/swkeys2.log" | tail -n 1)
	case "$made" in
		"0 "*|*" "[1-9]*|"")
			rm -rf "$SCRATCH"
			echo "  FAIL: $c on Software (HW) run again: made ahead, made as drawn: ${made:-none logged}"
			exit 1 ;;
	esac
	if [ -z "$h1" ] || [ "$h1" != "$h2" ]; then
		rm -rf "$SCRATCH"
		echo "  FAIL: $c on Software (HW) run again drew another picture ($h1, $h2)"
		exit 1
	fi
done
echo "  software renderer: a case run again generates no function as a draw first needs it"

# Cases whose failure is an out-of-bounds read or an overflow: they only
# fail on their own against a core built with
# SANITIZER=address,undefined,float-cast-overflow (GCC's undefined leaves
# out float to integer conversions), and a sanitizer report ends the run.
# present scans out frames while the frontend's sync slots grow from one
# to three, the frontend reading the image it was last given meanwhile.
# The software renderer runs them too, its output on the Vulkan device.
for c in upload_short big_triangles culled_strip culled_fan many_sprites present nine_frames fb_wrap uv_huge frame_on_depth dirty_whole_target depth_texture_far move_width_change frame_on_depth32 shuffle_left_of_offset split_clear_no_display; do
	"$SCRATCH/swdraw" --bios "$SCRATCH/$c.bin" $c
	for renderer in Vulkan paraLLEl-GS "Software (HW)"; do
		if ! UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
				VN_SYNC_GROW=1 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/$c.bin" VN_RENDERER=$renderer \
				timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2; then
			rm -rf "$SCRATCH"
			echo "  FAIL: $c, $renderer"
			exit 1
		fi
	done
done
rm -rf "$SCRATCH"

# Runahead: each frame run once from a same-instance savestate, the
# state loaded and the frame run again (VN_RUNAHEAD). tests/swdraw's
# draw_once draws most of the frame once, which only the GPU holds; the
# load gives it back, so the last frame is the one a straight run shows,
# at 1x and at 2x.
SCRATCH=$(mktemp -d)
${CC:-cc} -std=c89 -pedantic -Wall -Wno-long-long -O2 -I "$ROOT/libretro/libretro-common/include" \
	-o "$SCRATCH/swdraw" "$ROOT/tests/swdraw/main.c" $LIBS
"$SCRATCH/swdraw" --bios "$SCRATCH/draw_once.bin" draw_once >/dev/null
for sc in 1 2; do
	for ra in 0 1; do
		S2=$(mktemp -d)
		if [ $ra = 1 ]; then RA="VN_RUNAHEAD=1"; else RA=""; fi
		if ! env $RA VN_SCALE=$sc VN_HASH_IMAGE=1 VN_IDLE_BIOS=1 LRPS2_BIOS="$SCRATCH/draw_once.bin" VN_FRAMES=20 \
				timeout 300 "$DIR/vknegotiate" "$CORE" "$S2" v2 > "$SCRATCH/ra$ra.log" 2>&1; then
			cat "$SCRATCH/ra$ra.log"
			rm -rf "$S2" "$SCRATCH"
			echo "  FAIL: draw_once at ${sc}x, runahead $ra"
			exit 1
		fi
		rm -rf "$S2"
	done
	straight=$(sed -n 's/^ *image: .*hash \([0-9a-f]*\)$/\1/p' "$SCRATCH/ra0.log" | tail -n 1)
	ahead=$(sed -n 's/^ *image: .*hash \([0-9a-f]*\)$/\1/p' "$SCRATCH/ra1.log" | tail -n 1)
	if [ -z "$straight" ] || [ "$straight" != "$ahead" ]; then
		rm -rf "$SCRATCH"
		echo "  FAIL: draw_once at ${sc}x pictures ${ahead:-?} under runahead, ${straight:-?} straight"
		exit 1
	fi
done
rm -rf "$SCRATCH"
echo "  runahead: a same-instance load gives back what only the GPU held"

# A driver that runs out of device memory while the renderer comes up, at
# each allocation the renderer makes before it is up: the device is
# refused cleanly or the renderer comes up and runs. vkshim.c stands in for
# the loader the core opens, so this needs the real one by path; Linux only.
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*|Darwin) echo "skip: alloc modes are Linux only"; exit 0 ;; esac
REAL=$(ldconfig -p 2>/dev/null | awk '/libvulkan\.so\.1 /{print $NF; exit}')
if [ -z "$REAL" ]; then
	echo "skip: alloc modes need libvulkan.so.1"
	exit 0
fi
SHIM=$(mktemp -d)
${CC:-cc} -std=c99 -Wall -O2 -shared -fPIC \
	-isystem "$ROOT/3rdparty/vulkan-headers/include" \
	-o "$SHIM/libvulkan.so.1" "$DIR/vkshim.c" -ldl
for mode in v2alloc v1alloc; do
	for granted in 0 1 2 3 4 5 6 7; do
		SCRATCH=$(mktemp -d)
		if ! LD_LIBRARY_PATH="$SHIM" VN_REAL_VULKAN="$REAL" VN_ALLOC_OK=$granted VN_FRAMES=10 \
				timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" $mode; then
			rm -rf "$SCRATCH" "$SHIM"
			echo "  FAIL: Vulkan negotiation, $mode, $granted allocations granted"
			exit 1
		fi
		rm -rf "$SCRATCH"
	done
done

# A GS reset with three render targets drawn (tests/swdraw's
# reset_readback) writes all three back to local memory, waiting for the
# GPU once: as many queue submissions as the same with one target. The
# shim counts them (VN_COUNT_SUBMITS).
${CC:-cc} -std=c89 -pedantic -Wall -Wno-long-long -O2 \
	-I "$ROOT/libretro/libretro-common/include" \
	-o "$SHIM/swdraw" "$ROOT/tests/swdraw/main.c" $LIBS
for c in reset_readback reset_readback_one; do
	"$SHIM/swdraw" --bios "$SHIM/$c.bin" $c >/dev/null
	case $c in reset_readback) want=5A3C1E0F,0F1E3C5A,44332211 ;; *) want=5A3C1E0F ;; esac
	SCRATCH=$(mktemp -d)
	if ! LD_LIBRARY_PATH="$SHIM" VN_REAL_VULKAN="$REAL" VN_COUNT_SUBMITS=1 VN_EXPECT_RUN=$want \
			VN_IDLE_BIOS=1 LRPS2_BIOS="$SHIM/$c.bin" VN_FRAMES=30 \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SHIM/$c.log" 2>&1; then
		cat "$SHIM/$c.log"
		rm -rf "$SCRATCH" "$SHIM"
		echo "  FAIL: $c"
		exit 1
	fi
	rm -rf "$SCRATCH"
done
three=$(sed -n 's/^vkshim: \([0-9]*\) queue submissions$/\1/p' "$SHIM/reset_readback.log")
one=$(sed -n 's/^vkshim: \([0-9]*\) queue submissions$/\1/p' "$SHIM/reset_readback_one.log")
if [ -z "$three" ] || [ "$three" != "$one" ]; then
	rm -rf "$SHIM"
	echo "  FAIL: a GS reset with three targets made ${three:-?} submissions, with one ${one:-?}"
	exit 1
fi
echo "  GS reset, three targets written back: $three submissions, as with one"

# One local to host transfer across two render targets, one under the
# other in local memory (tests/swdraw's readback_two_targets): RAM gets
# both colours, and the reads of both wait for the GPU once, so as many
# submissions as the one-target case. The second target used to be left
# unread: the first, met again in the loose pass, counted as a second
# read with nothing drawn, and its empty read rect ended the search.
for c in readback_two_targets readback_one_target; do
	"$SHIM/swdraw" --bios "$SHIM/$c.bin" $c >/dev/null
	case $c in readback_two_targets) want=5A3C1E0F,0F1E3C5A ;; *) want=5A3C1E0F ;; esac
	SCRATCH=$(mktemp -d)
	if ! LD_LIBRARY_PATH="$SHIM" VN_REAL_VULKAN="$REAL" VN_COUNT_SUBMITS=1 VN_EXPECT_RUN=$want \
			VN_IDLE_BIOS=1 LRPS2_BIOS="$SHIM/$c.bin" VN_FRAMES=30 \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SHIM/$c.log" 2>&1; then
		cat "$SHIM/$c.log"
		rm -rf "$SCRATCH" "$SHIM"
		echo "  FAIL: $c"
		exit 1
	fi
	rm -rf "$SCRATCH"
done
two=$(sed -n 's/^vkshim: \([0-9]*\) queue submissions$/\1/p' "$SHIM/readback_two_targets.log")
one=$(sed -n 's/^vkshim: \([0-9]*\) queue submissions$/\1/p' "$SHIM/readback_one_target.log")
if [ -z "$two" ] || [ "$two" != "$one" ]; then
	rm -rf "$SHIM"
	echo "  FAIL: a read across two targets made ${two:-?} submissions, across one ${one:-?}"
	exit 1
fi
echo "  read across two targets: both in RAM, $two submissions, as with one"

# The memory ceilings (LRPS2_TEST_VK_MEM_CAP brings them down to a few
# megabytes): with an image that is over a third of the ceiling put on
# a cleanup list, the command buffer is submitted, without waiting for
# the GPU to go idle; past all of it the GPU is waited for. Either way
# the picture is the one drawn with no ceiling.
"$SHIM/swdraw" --bios "$SHIM/texture_rewind.bin" texture_rewind >/dev/null
for cap in none 3000000 1000000; do
	SCRATCH=$(mktemp -d)
	capenv=""
	[ $cap = none ] || capenv="LRPS2_TEST_VK_MEM_CAP=$cap"
	if ! env $capenv VN_VERBOSE=1 VN_HASH_IMAGE=1 VN_IDLE_BIOS=1 LRPS2_BIOS="$SHIM/texture_rewind.bin" VN_FRAMES=60 \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SHIM/cap_$cap.log" 2>&1; then
		cat "$SHIM/cap_$cap.log"
		rm -rf "$SCRATCH" "$SHIM"
		echo "  FAIL: texture_rewind, ceiling $cap"
		exit 1
	fi
	rm -rf "$SCRATCH"
done
hash_of() { sed -n 's/^ *image: .*hash \([0-9a-f]*\)$/\1/p' "$SHIM/cap_$1.log" | tail -n 1; }
ceil_of() { sed -n 's/.*Vulkan memory ceilings: \([0-9]*\) submits early, \([0-9]*\) waits for idle.*/\1 \2/p' "$SHIM/cap_$1.log"; }
want=$(hash_of none)
for cap in 3000000 1000000; do
	if [ -z "$want" ] || [ "$(hash_of $cap)" != "$want" ]; then
		rm -rf "$SHIM"
		echo "  FAIL: texture_rewind pictures $(hash_of $cap) with a ceiling of $cap, ${want:-?} without"
		exit 1
	fi
done
if [ "$(ceil_of 3000000)" != "1 0" ] || [ "$(ceil_of 1000000)" != "0 1" ]; then
	rm -rf "$SHIM"
	echo "  FAIL: ceilings of 3 MB and 1 MB gave '$(ceil_of 3000000)' and '$(ceil_of 1000000)' (submits, waits), not '1 0' and '0 1'"
	exit 1
fi
echo "  memory ceilings: a third submits without waiting, all of it waits, the picture the same"

# No heap allocation by the core once a game is running: cases that make
# a texture or palette every frame, or rewind one, run 600 frames with
# alloccount.c preloaded, which counts what the core allocates over
# frames 120 to 600 (the Vulkan driver's own allocations are not
# counted). Each new texture used to cost a hash cache node and a source
# set node, and a stream buffer's fence list a deque chunk now and then.
# A core built with an address sanitizer allocates every node itself,
# so that the sanitizer sees it, and is not counted.
if LC_ALL=C grep -q __asan_init "$CORE"; then
	alloc_cases=""
	echo "  steady state allocations: not counted, the core is built with ASan"
else
	alloc_cases="stream_t8 stream_ct32 clut_scales texture_rewind"
fi
${CC:-cc} -std=gnu99 -Wall -O2 -shared -fPIC -o "$SHIM/alloccount.so" "$DIR/alloccount.c" -ldl
for c in $alloc_cases; do
	"$SHIM/swdraw" --bios "$SHIM/$c.bin" $c >/dev/null
	SCRATCH=$(mktemp -d)
	if ! LD_PRELOAD="$SHIM/alloccount.so" VN_ALLOC_CORE="$CORE" VN_ALLOC_WINDOW=120,600 \
			VN_IDLE_BIOS=1 LRPS2_BIOS="$SHIM/$c.bin" VN_FRAMES=600 \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SHIM/alloc_$c.log" 2>&1; then
		cat "$SHIM/alloc_$c.log"
		rm -rf "$SCRATCH" "$SHIM"
		echo "  FAIL: $c with allocations counted"
		exit 1
	fi
	rm -rf "$SCRATCH"
	n=$(sed -n 's/^alloccount: \([0-9]*\) core allocations$/\1/p' "$SHIM/alloc_$c.log")
	if [ "$n" != 0 ]; then
		grep '^alloccount:' "$SHIM/alloc_$c.log"
		rm -rf "$SHIM"
		echo "  FAIL: $c: the core allocated ${n:-?} times over frames 120-600, not 0"
		exit 1
	fi
done
[ -z "$alloc_cases" ] || echo "  steady state: no core heap allocations over 480 frames of new textures and palettes"

# A 4-bit texture read off a 32-bit render target (tests/swdraw's
# t4_from_target): converted on the GPU, without the target going through
# local memory. The flat cases' frame holds the CLUT entry of the nibble
# the target was filled with, read from its first page and from its
# second, at 1x and at 2x (a texture made from local memory as it was
# gives entry 0); the shaded case's picture is the CPU
# conversion's, made with one queue submission fewer.
for c in t4_from_target t4_from_target_page t4_from_target_shaded; do
	"$SHIM/swdraw" --bios "$SHIM/$c.bin" $c >/dev/null
done
for c in t4_from_target t4_from_target_page; do
	for sc in 1 2; do
		SCRATCH=$(mktemp -d)
		if ! VN_SCALE=$sc VN_EXPECT_RUN=80708715 VN_IDLE_BIOS=1 LRPS2_BIOS="$SHIM/$c.bin" VN_FRAMES=60 \
				timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SHIM/t4.log" 2>&1; then
			cat "$SHIM/t4.log"
			rm -rf "$SCRATCH" "$SHIM"
			echo "  FAIL: $c at ${sc}x"
			exit 1
		fi
		rm -rf "$SCRATCH"
	done
done
for conv in gpu cpu; do
	opts=""
	[ $conv = cpu ] && opts="pcsx2_enable_hw_hacks=enabled;pcsx2_framebuffer_conversion=enabled"
	SCRATCH=$(mktemp -d)
	if ! LD_LIBRARY_PATH="$SHIM" VN_REAL_VULKAN="$REAL" VN_COUNT_SUBMITS=1 VN_HASH_IMAGE=1 VN_OPTIONS="$opts" \
			VN_IDLE_BIOS=1 LRPS2_BIOS="$SHIM/t4_from_target_shaded.bin" VN_FRAMES=60 \
			timeout 300 "$DIR/vknegotiate" "$CORE" "$SCRATCH" v2 > "$SHIM/t4_$conv.log" 2>&1; then
		cat "$SHIM/t4_$conv.log"
		rm -rf "$SCRATCH" "$SHIM"
		echo "  FAIL: t4_from_target_shaded, $conv conversion"
		exit 1
	fi
	rm -rf "$SCRATCH"
done
gpu_hash=$(sed -n 's/^ *image: .*hash \([0-9a-f]*\)$/\1/p' "$SHIM/t4_gpu.log" | tail -n 1)
cpu_hash=$(sed -n 's/^ *image: .*hash \([0-9a-f]*\)$/\1/p' "$SHIM/t4_cpu.log" | tail -n 1)
gpu_sub=$(sed -n 's/^vkshim: \([0-9]*\) queue submissions$/\1/p' "$SHIM/t4_gpu.log")
cpu_sub=$(sed -n 's/^vkshim: \([0-9]*\) queue submissions$/\1/p' "$SHIM/t4_cpu.log")
if [ -z "$gpu_hash" ] || [ "$gpu_hash" != "$cpu_hash" ]; then
	rm -rf "$SHIM"
	echo "  FAIL: a 4-bit read of a target pictures ${gpu_hash:-?} on the GPU, ${cpu_hash:-?} on the CPU"
	exit 1
fi
if [ -z "$gpu_sub" ] || [ -z "$cpu_sub" ] || [ "$gpu_sub" -ge "$cpu_sub" ]; then
	rm -rf "$SHIM"
	echo "  FAIL: the GPU 4-bit conversion made ${gpu_sub:-?} submissions, the CPU one ${cpu_sub:-?}"
	exit 1
fi
echo "  4-bit read of a target: the CPU conversion's picture, $gpu_sub submissions against $cpu_sub"
rm -rf "$SHIM"

# The Vulkan renderer under the Khronos validation layer with
# synchronization validation: no error. Issue #195's device losses on
# AMD: the expand index buffer copied in the init command buffer and
# indexed by the frame's draws with no barrier between, a GENERAL
# transition (the cleared null texture) making nothing visible, copies
# into a copy's destination landing in either order, and blend state
# for depth-only passes. Skipped without the layer, unless
# VN_REQUIRE_VALIDATION is set (CI installs it).
VLAYER=""
for d in ${VK_ADD_LAYER_PATH:-} /usr/share/vulkan/explicit_layer.d /usr/local/share/vulkan/explicit_layer.d /etc/vulkan/explicit_layer.d; do
	[ -f "$d/VkLayer_khronos_validation.json" ] && VLAYER=1
done
if [ -z "$VLAYER" ]; then
	if [ -n "${VN_REQUIRE_VALIDATION:-}" ]; then
		echo "  FAIL: no Khronos validation layer"
		exit 1
	fi
	echo "  skip: no Khronos validation layer"
else
	VAL=$(mktemp -d)
	${CC:-cc} -std=c89 -pedantic -Wall -Wno-long-long -O2 \
		-I "$ROOT/libretro/libretro-common/include" \
		-o "$VAL/swdraw" "$ROOT/tests/swdraw/main.c" $LIBS
	for c in stream_ct32 step_sprites many_copies column_passes step_depth depth_narrowed; do
		"$VAL/swdraw" --bios "$VAL/$c.bin" $c
		VK_LOADER_LAYERS_ENABLE='*validation*' \
		VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
		VN_FRAMES=20 VN_IDLE_BIOS=1 LRPS2_BIOS="$VAL/$c.bin" VN_RENDERER=Vulkan \
			timeout 600 "$DIR/vknegotiate" "$CORE" "$VAL" v2 >"$VAL/$c.log" 2>&1 || true
		if ! grep -q "vknegotiate v2: ok" "$VAL/$c.log" || grep -q "Validation Error" "$VAL/$c.log"; then
			grep "Validation Error" "$VAL/$c.log" | sort | uniq -c | head -n 5
			rm -rf "$VAL"
			echo "  FAIL: validation errors drawing $c"
			exit 1
		fi
	done
	# paraLLEl-GS the same way: its render passes, barriers and memory
	# are Granite's made smaller, and the layer is what says they still
	# hold.
	for c in stream_ct32 many_copies; do
		VK_LOADER_LAYERS_ENABLE='*validation*' \
		VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
		VN_FRAMES=20 VN_IDLE_BIOS=1 LRPS2_BIOS="$VAL/$c.bin" VN_RENDERER=paraLLEl-GS \
			timeout 600 "$DIR/vknegotiate" "$CORE" "$VAL" v2 >"$VAL/pgs.$c.log" 2>&1 || true
		if ! grep -q "vknegotiate v2: ok" "$VAL/pgs.$c.log" || grep -q "Validation Error" "$VAL/pgs.$c.log"; then
			grep "Validation Error" "$VAL/pgs.$c.log" | sort | uniq -c | head -n 5
			rm -rf "$VAL"
			echo "  FAIL: validation errors drawing $c with paraLLEl-GS"
			exit 1
		fi
	done
	# And on Vulkan 1.1 (the loader reporting 1.1 to the core): what
	# paraLLEl-GS needs of 1.2 comes from device extensions, the layer
	# holding the device to 1.1, and the picture is the full version's.
	"$VAL/swdraw" --bios "$VAL/scan_field.bin" scan_field
	for v in full 1.1; do
		env $( [ $v = 1.1 ] && echo VN_VULKAN_1_1=1 ) \
		VK_LOADER_LAYERS_ENABLE='*validation*' \
		VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
		VN_VERBOSE=1 VN_HASH_IMAGE=1 VN_FRAMES=60 VN_IDLE_BIOS=1 LRPS2_BIOS="$VAL/scan_field.bin" \
		VN_RENDERER=paraLLEl-GS timeout 600 "$DIR/vknegotiate" "$CORE" "$VAL" v2 >"$VAL/pgs.$v.log" 2>&1 || true
		if ! grep -q "vknegotiate v2: ok" "$VAL/pgs.$v.log" || grep -q "Validation Error" "$VAL/pgs.$v.log"; then
			grep "Validation Error" "$VAL/pgs.$v.log" | sort | uniq -c | head -n 5
			rm -rf "$VAL"
			echo "  FAIL: paraLLEl-GS on Vulkan $v"
			exit 1
		fi
	done
	v11_image=$(sed -n 's/.*image: \(.*\)/\1/p' "$VAL/pgs.1.1.log")
	if ! grep -q "Enabling device extension: VK_KHR_timeline_semaphore" "$VAL/pgs.1.1.log" ||
	   [ -z "$v11_image" ] || [ "$v11_image" != "$(sed -n 's/.*image: \(.*\)/\1/p' "$VAL/pgs.full.log")" ]; then
		rm -rf "$VAL"
		echo "  FAIL: paraLLEl-GS on Vulkan 1.1: not through the 1.2 extensions, or another picture (${v11_image:-none})"
		exit 1
	fi
	echo "  paraLLEl-GS on Vulkan 1.1: through the extensions, no validation error, the same picture"
	# The Deinterlacing option on a field-mode scanout whose fields differ
	# every vsync (issue #130): Off hands over the field, half the height;
	# Weave, Bob and Blend each give their own picture, none FastMAD's;
	# Automatic and Adaptive are FastMAD; BFF moves the weave a line.
	"$VAL/swdraw" --bios "$VAL/field_fade.bin" interlace_field_fade
	for m in Automatic Off "Weave TFF" "Weave BFF" "Bob TFF" "Blend TFF" "Adaptive TFF"; do
		t=$(echo "$m" | tr -d ' ')
		VN_OPTIONS="pcsx2_deinterlace_mode=$m" \
		VK_LOADER_LAYERS_ENABLE='*validation*' \
		VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
		VN_VERBOSE=1 VN_HASH_IMAGE=1 VN_FRAMES=61 VN_IDLE_BIOS=1 LRPS2_BIOS="$VAL/field_fade.bin" \
		VN_RENDERER=paraLLEl-GS timeout 600 "$DIR/vknegotiate" "$CORE" "$VAL" v2 >"$VAL/di.$t.log" 2>&1 || true
		if ! grep -q "vknegotiate v2: ok" "$VAL/di.$t.log" || grep -q "Validation Error" "$VAL/di.$t.log"; then
			grep "Validation Error" "$VAL/di.$t.log" | sort | uniq -c | head -n 5
			rm -rf "$VAL"
			echo "  FAIL: paraLLEl-GS deinterlacing $m"
			exit 1
		fi
		eval "di_$t=\"\$(sed -n 's/.*image: \(.*\)/\1/p' \"\$VAL/di.\$t.log\")\""
	done
	di_ok=1
	case "$di_Automatic" in 640x448,*) ;; *) di_ok=0 ;; esac
	case "$di_Off" in 640x224,*) ;; *) di_ok=0 ;; esac
	[ "$di_AdaptiveTFF" = "$di_Automatic" ] || di_ok=0
	for a in "$di_WeaveTFF" "$di_WeaveBFF" "$di_BobTFF" "$di_BlendTFF"; do
		n=0
		for b in "$di_Automatic" "$di_WeaveTFF" "$di_WeaveBFF" "$di_BobTFF" "$di_BlendTFF"; do
			[ "$a" = "$b" ] && n=$((n + 1))
		done
		[ "$n" = 1 ] && case "$a" in 640x448,*) ;; *) false ;; esac || di_ok=0
	done
	if [ $di_ok = 0 ]; then
		echo "    Automatic $di_Automatic, Off $di_Off, Adaptive $di_AdaptiveTFF"
		echo "    Weave $di_WeaveTFF / $di_WeaveBFF, Bob $di_BobTFF, Blend $di_BlendTFF"
		rm -rf "$VAL"
		echo "  FAIL: paraLLEl-GS deinterlacing: the option does not pick the method"
		exit 1
	fi
	echo "  paraLLEl-GS deinterlacing: Off the field, Weave, Bob and Blend each their own picture, Automatic and Adaptive FastMAD"
	# And without buffer device address, scalar block layout, 8-bit
	# storage, timeline semaphores (each submission's value then a fence)
	# or subgroup size control (the device's one subgroup size taken where
	# it is in range) or descriptor indexing (a render pass's textures a
	# fixed array of PGS_FIXED_TEXTURES), or 16-bit storage and shaderInt16
	# (the _no16 modules: halfwords as masked words, a primitive list entry
	# a word) - Vulkan 1.1, the extension or feature
	# hidden; every host-visible
	# allocation starting as 0xA5 bytes: the qword clears go as fills,
	# sampler feedback is left off, copies read their source through
	# vram_copy_nobda, batched by source buffer, and without 8-bit storage
	# the _no8 modules write bytes as masked words.
	# Uploads ordered after a draw (24-bit pixels straddling words, 4-bit
	# and 8-bit high parts, two staging blocks in one batch) or flushed in
	# parts (through a 24-bit pixel, between 4-bit pairs), readbacks,
	# local copies (one between two formats), a blur through sampler
	# feedback, sixteen textures in one pass, bindless pools used up and
	# handed back, and the scanned field all come out as with it.
	: > "$VAL/v11.jobs"
	for c in upload_busy upload_busy_blocks copy_then_upload readback_t4hh readback_parts column_passes \
	         many_copies alpha_under_depth blur_in_place many_textures many_textures_loop \
	         upload_cut_pixel upload_t4_pairs copy_cross_format; do
		frames=
		variants="bda nobda noscalar no8 notimeline nosubgroupsize noindexing all no16 all16"
		case $c in
			upload_busy)        expect=78123456,58563412,9a563412 ;;
			upload_busy_blocks) expect=78444444,78666666 ;;
			copy_then_upload)   expect=78563412 ;;
			readback_t4hh)      expect=55555555 ;;
			readback_parts)     expect=00112233,00445566 ;;
			column_passes)      expect=00181818,00505050,00404040 ;;
			many_copies)        expect=78563412 ;;
			copy_cross_format)  expect=34123412,def0def0 ;;
			alpha_under_depth)  expect=40404040,c0c0c0c0,58585858,d8d8d8d8 ;;
			blur_in_place)      expect=ffffffff ;;
			# Transfers flushed in parts: without BDA a part's scratch
			# keeps room for the bytes it skips, left uncopied.
			upload_cut_pixel)   expect=00123456 variants="bda nobda no8 no16 all16" ;;
			upload_t4_pairs)    expect=55555555,aaaaaaaa variants="bda nobda no8 no16 all16" ;;
			many_textures)      expect=00080808,00404040,00686868,00808080 ;;
			# Bindless pools used up and handed back seven times, where
			# each is handed back on a main timeline value: the timeline
			# semaphore path, which takes far longer under validation, has
			# its own descriptor timeline.
			many_textures_loop) expect=00080808,00404040,00686868,00808080 frames=1030
			                    variants="notimeline all all16" ;;
		esac
		# (as many frames as the case asks for, not the harness's 120: the
		# validation layer's cost is the frames' as much as the boot's)
		need=$("$VAL/swdraw" --bios "$VAL/$c.bin" $c | sed -n 's/^frames //p')
		frames=${frames:-$need}
		for v in $variants; do
			echo "$c $v $expect ${frames:--}" >> "$VAL/v11.jobs"
		done
	done
	# The runs go side by side (VN_JOBS at a time, the processors by
	# default), each with a data directory of its own, longest first;
	# they are judged in order after.
	cat > "$VAL/v11.sh" <<'JOB'
# $1 case, $2 variant, $3 the words it must hold, $4 frames or -
c=$1 v=$2 expect=$3 frames=$4
[ "$frames" = - ] && frames=
no16=
case $v in
	bda)      hide= ;;
	nobda)    hide=VK_KHR_buffer_device_address ;;
	noscalar) hide=VK_EXT_scalar_block_layout ;;
	no8)      hide=VK_KHR_8bit_storage ;;
	notimeline) hide=VK_KHR_timeline_semaphore ;;
	nosubgroupsize) hide=VK_EXT_subgroup_size_control ;;
	noindexing) hide=VK_EXT_descriptor_indexing ;;
	# All of them: Vulkan 1.1 with 16-bit storage alone.
	all)      hide=VK_KHR_buffer_device_address,VK_EXT_scalar_block_layout,VK_KHR_8bit_storage,VK_KHR_timeline_semaphore,VK_EXT_subgroup_size_control,VK_EXT_descriptor_indexing ;;
	# Neither shaderInt16 nor 16-bit storage: the _no16 modules.
	no16)     hide= no16=1 ;;
	all16)    hide=VK_KHR_buffer_device_address,VK_EXT_scalar_block_layout,VK_KHR_8bit_storage,VK_KHR_timeline_semaphore,VK_EXT_subgroup_size_control,VK_EXT_descriptor_indexing no16=1 ;;
esac
mkdir -p "$VAL/d.$c.$v"
# (the cache the runs before left, each its own copy)
[ -d "$VAL/pcsx2" ] && cp -R "$VAL/pcsx2" "$VAL/d.$c.$v/"
status=0
env ${hide:+VN_HIDE_EXT=$hide} ${no16:+VN_NO_16BIT=1} \
VN_VULKAN_1_1=1 VN_POISON_MEMORY=1 VN_VERBOSE=1 VK_LOADER_LAYERS_ENABLE='*validation*' \
VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
VN_EXPECT_RUN=$expect VN_IDLE_BIOS=1 LRPS2_BIOS="$VAL/$c.bin" VN_RENDERER=paraLLEl-GS ${frames:+VN_FRAMES=$frames} \
	timeout 900 "$DIR/vknegotiate" "$CORE" "$VAL/d.$c.$v" v2 >"$VAL/$c.$v.log" 2>&1 || status=$?
printf "%s\n" "$status" > "$VAL/$c.$v.status"
rm -rf "$VAL/d.$c.$v"
echo "$hide" > "$VAL/$c.$v.hide"
JOB
	sort -k4,4nr "$VAL/v11.jobs" \
		| VAL="$VAL" DIR="$DIR" CORE="$CORE" xargs -P "${VN_JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}" -L 1 sh "$VAL/v11.sh"
	while read c v expect frames; do
			hide=$(cat "$VAL/$c.$v.hide")
			# No extension hidden is enabled; with none hidden, BDA is.
			shown=0
			for e in $(echo "${hide:-VK_KHR_buffer_device_address}" | tr ',' ' '); do
				n=$(grep -c "Enabling device extension: $e\.\$" "$VAL/$c.$v.log") || true
				shown=$((shown + n))
			done
			[ -n "$hide" ] || shown=$((1 - shown))
			if ! grep -q "vknegotiate v2: ok" "$VAL/$c.$v.log" || grep -q "Validation Error" "$VAL/$c.$v.log" ||
			   [ "$shown" != 0 ]; then
				grep "Validation Error\|FAIL" "$VAL/$c.$v.log" | sort | uniq -c | head -n 5
				echo "  child exit: $(cat "$VAL/$c.$v.status")"
				tail -n 80 "$VAL/$c.$v.log"
				echo "  retained failure artifacts: $VAL"
				echo "  FAIL: paraLLEl-GS on Vulkan 1.1 ($v): $c"
				exit 1
			fi
	done < "$VAL/v11.jobs"
	for hide in VK_KHR_buffer_device_address VK_EXT_scalar_block_layout VK_KHR_8bit_storage VK_KHR_timeline_semaphore \
	            VK_EXT_subgroup_size_control VK_EXT_descriptor_indexing no16; do
		env $( [ $hide = no16 ] && echo VN_NO_16BIT=1 || echo VN_HIDE_EXT=$hide ) VN_VULKAN_1_1=1 VN_POISON_MEMORY=1 \
		VK_LOADER_LAYERS_ENABLE='*validation*' VN_HASH_IMAGE=1 VN_FRAMES=60 VN_IDLE_BIOS=1 \
		LRPS2_BIOS="$VAL/scan_field.bin" VN_RENDERER=paraLLEl-GS \
			timeout 600 "$DIR/vknegotiate" "$CORE" "$VAL" v2 >"$VAL/pgs.$hide.log" 2>&1 || true
		if [ "$(sed -n 's/.*image: \(.*\)/\1/p' "$VAL/pgs.$hide.log")" != "$v11_image" ] ||
		   grep -q "Validation Error" "$VAL/pgs.$hide.log"; then
			rm -rf "$VAL"
			echo "  FAIL: paraLLEl-GS without $hide: another picture or a validation error"
			exit 1
		fi
	done
	# A PSMT8 texture uploaded and drawn every round (stream_t8): the state
	# at the end is the full run's, but for the sections any two runs
	# differ in ("Gif" to "GIFdma", the timing, and "cdvd" to "deci2").
	"$VAL/swdraw" --bios "$VAL/stream_t8.bin" stream_t8
	for hide in none VK_KHR_buffer_device_address VK_EXT_scalar_block_layout VK_KHR_8bit_storage VK_KHR_timeline_semaphore \
	            VK_EXT_subgroup_size_control VK_EXT_descriptor_indexing \
	            VK_KHR_buffer_device_address,VK_EXT_scalar_block_layout,VK_KHR_8bit_storage,VK_KHR_timeline_semaphore,VK_EXT_subgroup_size_control,VK_EXT_descriptor_indexing \
	            no16; do
		mkdir -p "$VAL/st.$hide"
		env $( case $hide in none) ;; no16) echo VN_NO_16BIT=1 ;; *) echo VN_HIDE_EXT=$hide ;; esac ) VN_VULKAN_1_1=1 VN_POISON_MEMORY=1 \
		VN_FRAMES=120 VN_DUMP_STATE="$VAL/st.$hide.state" VN_IDLE_BIOS=1 LRPS2_BIOS="$VAL/stream_t8.bin" \
		VN_RENDERER=paraLLEl-GS timeout 600 "$DIR/vknegotiate" "$CORE" "$VAL/st.$hide" v2 >"$VAL/st.$hide.log" 2>&1 || true
		[ $hide = none ] && continue
		f="$VAL/st.none.state"
		tag() { grep -abo "$2" "$1" | head -n 1 | cut -d: -f1; }
		g0=$(tag "$f" Gif); g1=$(tag "$f" GIFdma); c0=$(tag "$f" cdvd); c1=$(tag "$f" deci2)
		n=$(cmp -l "$f" "$VAL/st.$hide.state" 2>/dev/null | awk -v g0="$g0" -v g1="$g1" -v c0="$c0" -v c1="$c1" \
			'{ o = $1 - 1; if (!((o >= g0 && o < g1) || (o >= c0 && o < c1))) n++ } END { print n + 0 }')
		if [ -z "$g0" ] || [ -z "$c0" ] || [ ! -s "$VAL/st.$hide.state" ] ||
		   [ "$(wc -c < "$f")" != "$(wc -c < "$VAL/st.$hide.state")" ] || [ "$n" != 0 ]; then
			rm -rf "$VAL"
			echo "  FAIL: stream_t8 without $hide ends in another state (${n:-?} bytes)"
			exit 1
		fi
	done
	# Without 16-bit storage and shaderInt16, what goes through the _no16
	# modules ends in the state the full run does: a PSMCT16 frame (halfwords
	# stored as masked words), sixteen palettes (CLUT words), FST UVs and
	# scissors (unpacked from words). Each case ends in one state run after
	# run; frame_on_depth, its frame and Z overlapping, does not.
	for c in stream_frame16 t4_many_palettes step_lines stream_ct32; do
		"$VAL/swdraw" --bios "$VAL/$c.bin" $c
		for v in full no16; do
			mkdir -p "$VAL/s16.$v"
			env $( [ $v = no16 ] && echo VN_NO_16BIT=1 ) VN_VULKAN_1_1=1 VN_POISON_MEMORY=1 \
			VN_FRAMES=120 VN_DUMP_STATE="$VAL/s16.$c.$v.state" VN_IDLE_BIOS=1 LRPS2_BIOS="$VAL/$c.bin" \
			VN_RENDERER=paraLLEl-GS timeout 600 "$DIR/vknegotiate" "$CORE" "$VAL/s16.$v" v2 >"$VAL/s16.$c.$v.log" 2>&1 || true
		done
		f="$VAL/s16.$c.full.state"
		g0=$(tag "$f" Gif); g1=$(tag "$f" GIFdma); c0=$(tag "$f" cdvd); c1=$(tag "$f" deci2)
		n=$(cmp -l "$f" "$VAL/s16.$c.no16.state" 2>/dev/null | awk -v g0="$g0" -v g1="$g1" -v c0="$c0" -v c1="$c1" \
			'{ o = $1 - 1; if (!((o >= g0 && o < g1) || (o >= c0 && o < c1))) n++ } END { print n + 0 }')
		if [ -z "$g0" ] || [ -z "$c0" ] || [ ! -s "$VAL/s16.$c.no16.state" ] ||
		   [ "$(wc -c < "$f")" != "$(wc -c < "$VAL/s16.$c.no16.state")" ] || [ "$n" != 0 ]; then
			rm -rf "$VAL"
			echo "  FAIL: $c without 16-bit storage ends in another state (${n:-?} bytes)"
			exit 1
		fi
		rm -f "$f" "$VAL/s16.$c.no16.state"
	done
	echo "  paraLLEl-GS without buffer device address, scalar block layout, 8-bit storage, timeline semaphores, subgroup size control, descriptor indexing or 16-bit storage and shaderInt16: the same memory and picture, no validation error"
	# The device lost at the 30th present with a palette the GPU drew in
	# use, and reopened under the renderer: nothing of the old device is
	# used or freed on the new one (the texture cache's download textures
	# and snapshots, the GPU palette's targets), and the device the reopen
	# made is destroyed with it.
	"$VAL/swdraw" --bios "$VAL/palette_bilinear_drawn.bin" palette_bilinear_drawn
	LRPS2_TEST_VK_LOSE_AT=30 VK_LOADER_LAYERS_ENABLE='*validation*' VN_VERBOSE=1 \
	VN_FRAMES=60 VN_IDLE_BIOS=1 LRPS2_BIOS="$VAL/palette_bilinear_drawn.bin" VN_RENDERER=Vulkan \
		timeout 600 "$DIR/vknegotiate" "$CORE" "$VAL" v2 >"$VAL/lost.log" 2>&1 || true
	if ! grep -q "vknegotiate v2: ok" "$VAL/lost.log" || ! grep -q "Reopening GS with new device and existing renderer" "$VAL/lost.log" \
			|| grep -q "Validation Error" "$VAL/lost.log"; then
		grep "Validation Error" "$VAL/lost.log" | sed 's/.*Validation Error: \(\[ [^]]* \]\).*/\1/' | sort | uniq -c | head -n 5
		rm -rf "$VAL"
		echo "  FAIL: the device lost under the renderer leaves objects of the old one"
		exit 1
	fi
	rm -rf "$VAL"
	echo "  validation layer, synchronization included: no error"
	echo "  the device lost under the renderer: reopened, nothing of the old one left"
fi
