#!/bin/sh
# paraLLEl-GS vertex-kick harness. Mirrors tests/gs/build.sh.
#
# pgs_layout_check  : the shared structs must keep the exact sizes and
#                     offsets the precompiled shader bank was built against.
# pgs_c89_check     : the kernel header must compile as strict C89.
# pgs_layout_check_c : the core's C view of the shared structs (the host-C
#                     half of data_structures.h) must keep the same sizes
#                     and offsets, compiled as strict C89.
# pgs_field_scanout : the high-res scanout factors of field-rendered games
#                     and the sample layers the circuit shader reads for them.
# pgs_scanout_exec  : the shipped scanout circuit drawn on a Vulkan device
#                     (llvmpipe will do) over a VRAM of known contents,
#                     every output pixel against that sample-layer model,
#                     the tent reconstruction included.
# pgs_ss_copies     : which texture reads carry super samples without the
#                     full super-sampled textures option, and the embedded
#                     triangle_setup built with the switch that selects them.
# pgs_empty_instance : a render pass flushed with an empty last instance
#                     sizes only the instances with a bounding box.
# pgs_palette_samples : a palette read of a super-sampled texture takes the
#                     texel's own sample, as neighbouring texels of an 8-bit
#                     view are other bytes.
# pgs_page_runs     : a state load writes exactly the VRAM pages it changes.
# pgs_host_copy     : a host transfer flushed in parts writes each pixel in
#                     one part and copies each part only from the first
#                     byte it reads (vram_copy.comp's skips, read out of it).
# pgs_vertex_oracle : the C89 kernels must write bytes identical to the
#                     muglm field-by-field bodies they replace.
# pgs_queue_equiv   : a ring-buffer vertex queue must deliver the same
#                     (position, attribute) triples to drawing_kick_append
#                     as the shift queue, for every topology.
# pgs_prim_record_equiv : the cached per-primitive record must equal one
#                     rebuilt from the registers every primitive -- a register
#                     writer that forgets its dirty bit shows up here.
# pgs_parallelogram_equiv : the scalar rewrite of the two gs_util predicates
#                     must agree with the muglm form, float path included --
#                     NaN, +/-0 and infinity all appear in the inputs.
# pgs_util_equiv    : pgs_util.c (paraLLEl-GS's page rects, texture extents,
#                     feedback and parallelogram tests, and the header's
#                     block mask) against the C++ it replaces.
# pgs_vram_copy_equiv : pgs_vram_readback/pgs_vram_upload (pgs_util.c)
#                     against the vram_readback/vram_upload templates they
#                     replace, every pixel format, wrapping rects and masks.
# pgs_uv_bb_equiv   : pgs_compute_uv_bb/pgs_deduce_color_feedback_mode
#                     (pgs_util.c) against the templates they replace: the
#                     texel box a primitive reads and whether its texels
#                     land 1:1 on the pixels it draws.
# pgs_degenerate_equiv : pgs_draw_is_degenerate (pgs_util.c) against the
#                     draw_is_degenerate it replaces, every field it reads
#                     over its values and the rest of the bits at random.
# pgs_texture_levels_equiv : pgs_texture_upload_levels and pgs_texture_upload_tex1
#   (pgs_util.c) against drawing_kick_update_texture's mip levels and TEX1
# pgs_texture_rect_equiv : pgs_compute_effective_texture_rect (pgs_util.c)
#   against GSRenderer::compute_effective_texture_rect
# pgs_buffer_rect_equiv : pgs_compute_buffer_page_rect (pgs_util.c) against
#   GSInterface::compute_fb_rect and compute_z_rect
# pgs_tex_reads_equiv : pgs_texture_uv_page_rect and pgs_state_is_z_sensitive
#   (pgs_util.c) against texture_page_rects_read_uv and state_is_z_sensitive
# pgs_bit_runs_equiv : pgs_bits_lowest_run (pgs_util.c) walking page masks
#   run by run against the bit-by-bit walk, through the range merger
# pgs_tex_pages_equiv : pgs_texture_region_page_rect and
#   pgs_texture_level_page_rects (pgs_util.c) against
#   texture_page_rects_read_region and update_texture_page_rects
# pgs_gif_handler_equiv : pgs_gif_packed_handler (pgs_util.c) and its table
#   against update_optimized_gif_handler's chain of tag tests
# pgs_transfer_equiv : pgs_transfer_upload_qwords, pgs_transfer_readback_bytes and
#   pgs_copy_cache_hazard (pgs_util.c) against init_transfer and flush_pending_transfer
# pgs_copy_items_equiv : pgs_copy_workgroups and pgs_copy_work_items (pgs_util.c)
#   against emit_copy_vram's work item loops
# pgs_copy_order_equiv : pgs_transfer_descriptor and pgs_copy_dispatches (pgs_util.c)
#   against flush_transfer's copy descriptors and dispatch order
# pgs_upload_info_equiv : pgs_upload_info_init, pgs_upload_level_source and
#   pgs_upload_info_next_level (pgs_util.c) against upload_texture's registers
# pgs_binning_equiv : pgs_hierarchical_binning, pgs_binning_shared_1024 and
#   pgs_binning_blend_demote (pgs_util.c) against the binning setup
# pgs_palette_lines_equiv : pgs_forwarded_palette_lines (pgs_util.c)
#                     against the forwarded-palette line test it replaces:
#                     two lines drawing a palette from a texture row.
# pgs_pass_tiling_equiv : pgs_coarse_tile_size_log2 and the per-instance
#                     sampling decision (pgs_util.c) against the stretch of
#                     flush_render_pass they replace, thresholds included.
# pgs_upload_tex0_equiv : pgs_texture_upload_tex0 (pgs_util.c) against
#                     the texture descriptor clean-up it replaces, every
#                     texture and palette format and CSA.
# pgs_feedback_equiv : pgs_feedback_check (pgs_feedback.c) against the
#                     update_color_feedback_state it replaces: textures at,
#                     or straddling into, the frame and depth buffers.
# pgs_prim_state_equiv : pgs_prim_state.c against drawing_kick_update_state
# pgs_texture_policy_equiv : pgs_texture_policy.c against the texture cache policy of
#   drawing_kick_update_texture
# pgs_prim_raster_equiv : pgs_prim_raster.h (inline) against the scissor, pixel box,
#   shape state, frame buffer wrap and box growth of drawing_kick_append
# pgs_rr5_backdrop_equiv : pgs_rr5_backdrop.c against drawing_kick_append's split of
#   Ridge Racer V's widened backdrop (no multiply-adds fused, as in the core)
# pgs_backbuffer_equiv : pgs_backbuffer.c against promote_render_pass_to_backbuffer
#   (its texture clamp as before f10835f689)
# pgs_shading_scan_equiv : pgs_shading_alias_scan and pgs_shading_variant_flags
#   (pgs_backbuffer.c) against dispatch_shading's FB/Z alias scan and flags
# pgs_instance_runs_equiv : pgs_instance_next_run and pgs_instance_ranges
#   (pgs_backbuffer.c) against flush_rendering's split of multi-instance passes
# pgs_prebuild_equiv : pgs_ubershader_variants (pgs_prebuild.c) against
#   kick_compilation_tasks's ubershader variant loops, at every rate
# pgs_prebuild_lists_equiv : pgs_copy_variants, pgs_upload_variants and
#   pgs_binning_variants (pgs_prebuild.c) against kick_compilation_tasks's lists
# pgs_scanout_equiv : pgs_scanout.c against vsync's scanout setup, compute_circuit_rect
#   and render_pass_instance_is_deduced_blur
# pgs_crtc_equiv : pgs_scanout_anti_blur and pgs_crtc_rects (pgs_scanout.c) against
#   vsync's CRTC circuit code
# pgs_scanout_width_equiv : pgs_scanout_sampling_rate, pgs_scanout_adapt_width and
#   pgs_scanout_raw_circuit (pgs_scanout.c) against vsync's code for them
# pgs_scanout_merge_equiv : pgs_scanout_viewport and pgs_extwrite_setup (pgs_scanout.c)
#   against vsync's circuit viewports and EXTWRITE push constants
#                     and its state vector: what a draw's registers make
#                     of its primitives' state, texture words and record.
# pgs_clut_equiv    : pgs_clut.c against the front of handle_clut_upload
#                     and rewrite_forwarded_clut_upload it replaces: CLUT
#                     loads, and palettes read from the lines that drew them.
# pgs_clut_batch_equiv : pgs_clut_descriptors and the CLUT batches (pgs_clut.c)
#   against flush_palette_upload
# pgs_palette_memo_equiv : pgs_palette_memo.c against the palette
#                     memoization in handle_clut_upload it replaces:
#                     repeated uploads, punch-throughs, replacing uploads.
# pgs_phase_lut_equiv : pgs_phase_lut.c against the init_phase_lut it
#                     replaces, every super-sampling setting, both levels.
#                     Built against libstdc++, whose std::sort it follows.
# pgs_instance_hazard_equiv : pgs_instance_hazard_mask (pgs_util.c)
#                     against the render pass instance hazard test it
#                     replaces: which instances touch the same pages.
# pgs_renderer_helpers_equiv : six small renderer helpers (pgs_util.c)
#                     against the gs_renderer.cpp functions they replace:
#                     depth format, copy pipeline key, CLUT format, tile
#                     alignment, the field-render guess.
# pgs_page_tracker_equiv : pgs_page_tracker.c against the C++ page tracker
#                     it replaces (kept as pgs_page_tracker_reference.*),
#                     answers, host calls in order and images released;
#                     once as shipped and once with a page's room of 3.
# pgs_kick_bench    : ns/vertex per candidate.
# pgs_bank_splice   : puts a rebuilt SPIR-V module back into the shader
#                     bank, or takes one out; checked here by a splice that
#                     replaces nothing.
# pgs_bank_caps     : no bank module needs a 16-bit storage feature that
#                     paraLLEl-GS neither requires nor checks for, and each
#                     one needing buffer device address has a _nobda
#                     variant or goes unused without it.
# pgs_spv_canon     : canonical form of a SPIR-V disassembly, for
#                     grid_fold.sh, which checks a shader change leaves the
#                     other grids' folded code as it was.
#
# Everything above runs on x86 and again on aarch64 under qemu, because the
# pair kernels branch on the host ISA and the NEON arm is the one the core's
# main target takes.
#
# Everything runs under BOTH g++ and clang++. The two disagree about which
# field they compile well -- gcc rebuilds the packed UV in six instructions
# where clang uses two, clang splits the ST pair into two moves where gcc
# merges them -- so a number from one compiler decides nothing here.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
PGS="$ROOT/pcsx2/GS/parallel-gs"
INC="-I$DIR -I$PGS/gs -I$ROOT/libretro/libretro-common/include"

for CC in gcc clang; do
	command -v "$CC" >/dev/null 2>&1 || continue
	echo "=== $CC -std=c89 -pedantic ==="
	$CC -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 $INC \
	    -c "$DIR/pgs_c89_check.c" -o "$DIR/pgs_c89_check.o"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $INC \
	    -c "$DIR/pgs_layout_check_c.c" -o "$DIR/pgs_layout_check_c.o"
	echo "    clean"
done
rm -f "$DIR/pgs_c89_check.o" "$DIR/pgs_layout_check_c.o"

for CC in gcc clang; do
	command -v "$CC" >/dev/null 2>&1 || continue
	echo "=== $CC pgs_field_scanout, pgs_ss_copies, pgs_empty_instance, pgs_palette_samples ==="
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $SANFLAGS -o "$DIR/pgs_field_scanout" "$DIR/pgs_field_scanout.c"
	"$DIR/pgs_field_scanout"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $SANFLAGS -o "$DIR/pgs_ss_copies" "$DIR/pgs_ss_copies.c"
	"$DIR/pgs_ss_copies" "$PGS/gs/shaders/slangmosh.c"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $SANFLAGS -o "$DIR/pgs_empty_instance" "$DIR/pgs_empty_instance.c"
	"$DIR/pgs_empty_instance"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $SANFLAGS -o "$DIR/pgs_palette_samples" "$DIR/pgs_palette_samples.c"
	"$DIR/pgs_palette_samples"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $SANFLAGS -o "$DIR/pgs_page_runs" "$DIR/pgs_page_runs.c"
	"$DIR/pgs_page_runs"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $SANFLAGS -o "$DIR/pgs_host_copy" "$DIR/pgs_host_copy.c"
	"$DIR/pgs_host_copy" "$PGS/gs/shaders/vram_copy.comp"
	# The bank tools: a splice with nothing to replace must give the bank
	# back byte for byte.
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $SANFLAGS -o "$DIR/pgs_bank_splice" "$DIR/pgs_bank_splice.c"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $SANFLAGS -o "$DIR/pgs_spv_canon" "$DIR/pgs_spv_canon.c"
	"$DIR/pgs_bank_splice" "$PGS/gs/shaders/slangmosh.c" "$DIR/bank_roundtrip.c" > /dev/null
	cmp "$PGS/gs/shaders/slangmosh.c" "$DIR/bank_roundtrip.c" && echo "bank round trip: ok"
	rm -f "$DIR/bank_roundtrip.c"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $SANFLAGS -o "$DIR/pgs_bank_caps" "$DIR/pgs_bank_caps.c"
	"$DIR/pgs_bank_caps" "$PGS/gs/shaders/slangmosh.c"
done

# A shader change must leave the grids it does not touch folding to the
# same code (grid_fold.sh, against origin/master). Needs the SPIR-V tools.
if command -v glslc >/dev/null 2>&1 && command -v spirv-opt >/dev/null 2>&1 &&
   command -v spirv-dis >/dev/null 2>&1; then
	echo "=== grid fold against ${GRID_FOLD_REF:-origin/master} ==="
	sh "$DIR/grid_fold.sh" "${GRID_FOLD_REF:-origin/master}"
else
	echo
	echo "skipping the grid fold lane (no glslc / spirv-tools)"
fi

# Every module's reflection record is what shaderbank_reflect.py makes of
# its SPIR-V (the record a module added with shaderbank_add.py gets), and
# each module built with glslc 2023.8 is what its source builds to: the
# _nobda variants included, and the BDA modules the same source makes.
if command -v python3 >/dev/null 2>&1; then
	echo "=== shader bank records ==="
	python3 -B "$DIR/shaderbank_reflect.py" --check "$PGS/gs/shaders/slangmosh.c"
fi
# Every module a device without scalar block layout is given (all but
# those declaring PhysicalStorageBufferAddresses, which need it there too)
# is valid SPIR-V for Vulkan 1.1 laid out without it.
if command -v spirv-val >/dev/null 2>&1 && command -v spirv-dis >/dev/null 2>&1; then
	echo "=== shader bank without scalar block layout ==="
	B=$(mktemp -d)
	sh "$DIR/shaderbank.sh" "$B" > /dev/null
	for f in "$B"/[0-9]*.spv; do
		grep -q PhysicalStorageBufferAddresses "${f%.spv}.dis" && continue
		if ! spirv-val --target-env vulkan1.1 "$f"; then
			rm -rf "$B"
			echo "  FAIL: bank module $(basename "$f" .spv) needs scalar block layout"
			exit 1
		fi
	done
	rm -rf "$B"
	echo "    every one valid"
else
	echo
	echo "skipping the scalar block layout check (no spirv-val / spirv-dis)"
fi
case $(glslc --version 2>/dev/null) in
	"shaderc 2023.8"*)
		echo "=== shader bank modules against their sources ==="
		sh "$DIR/shaderbank_build.sh" check ;;
	*)	echo
		echo "skipping the bank source check (no glslc from shaderc 2023.8)" ;;
esac

# The scanout circuit as shipped, run on a Vulkan device. The module
# comes out of the bank; the vertex shader is built here. Needs the
# Vulkan loader and glslangValidator; llvmpipe is picked up through
# VK_ICD_FILENAMES when set, so a machine without a GPU can run it too.
if command -v glslangValidator >/dev/null 2>&1 &&
   printf '#include <vulkan/vulkan.h>\nint main(void){return 0;}' |
   cc -x c -std=c99 -I"$ROOT/3rdparty/vulkan-headers/include" - -o "$DIR/vk_probe" -lvulkan 2>/dev/null; then
	rm -f "$DIR/vk_probe"
	echo "=== scanout circuit on a Vulkan device ==="
	"$DIR/pgs_bank_splice" -x "$PGS/gs/shaders/slangmosh.c" "sample_circuit[0]=$DIR/sample_circuit_0.spv" \
		"sample_circuit_gpu24=$DIR/sample_circuit_gpu24.spv" > /dev/null
	glslangValidator -V --target-env vulkan1.1 "$DIR/pgs_fullscreen.vert" -o "$DIR/pgs_fullscreen.spv" > /dev/null
	cc -std=c99 -pedantic -Wall -Wextra -O2 -I"$ROOT/3rdparty/vulkan-headers/include" -I"$PGS/gs" \
	   -I"$ROOT/libretro/libretro-common/include" \
	   -o "$DIR/pgs_scanout_exec" "$DIR/pgs_scanout_exec.c" -lvulkan
	"$DIR/pgs_scanout_exec" "$DIR/sample_circuit_0.spv" "$DIR/pgs_fullscreen.spv" "$DIR/sample_circuit_gpu24.spv"
	rm -f "$DIR/sample_circuit_0.spv" "$DIR/pgs_fullscreen.spv" "$DIR/sample_circuit_gpu24.spv"
else
	echo
	echo "skipping the scanout circuit lane (no Vulkan loader / glslangValidator)"
fi

# -msse2 selects the SSE2 pair bodies (one compare per min/max pair),
# the shape a build below SSE4.1 takes; -msse4.1 selects pminsd/pmaxsd.
# Both have to be built and run, or the fallback is only a claim.
for CXX in g++ clang++; do
	command -v "$CXX" >/dev/null 2>&1 || continue
	for ISA in "-msse2" "-msse4.1"; do
	echo "=== $CXX $ISA ==="
	for t in pgs_layout_check pgs_vertex_oracle pgs_queue_equiv pgs_prim_record_equiv pgs_parallelogram_equiv pgs_kick_bench; do
		$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/$t" "$DIR/$t.cpp"
	done
	"$DIR/pgs_layout_check"
	"$DIR/pgs_vertex_oracle"
	"$DIR/pgs_queue_equiv"
	"$DIR/pgs_prim_record_equiv"
	"$DIR/pgs_parallelogram_equiv"
	case $CXX in clang++) CC=clang ;; *) CC=gcc ;; esac
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $ISA $INC -c "$PGS/gs/pgs_util.c" -o "$DIR/pgs_util.o"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_util_equiv" "$DIR/pgs_util_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_util_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_vram_copy_equiv" "$DIR/pgs_vram_copy_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_vram_copy_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_uv_bb_equiv" "$DIR/pgs_uv_bb_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_uv_bb_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_degenerate_equiv" "$DIR/pgs_degenerate_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_degenerate_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_palette_lines_equiv" "$DIR/pgs_palette_lines_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_palette_lines_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_texture_levels_equiv" "$DIR/pgs_texture_levels_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_texture_levels_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_texture_rect_equiv" "$DIR/pgs_texture_rect_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_texture_rect_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_buffer_rect_equiv" "$DIR/pgs_buffer_rect_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_buffer_rect_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_tex_reads_equiv" "$DIR/pgs_tex_reads_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_tex_reads_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_bit_runs_equiv" "$DIR/pgs_bit_runs_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_bit_runs_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_tex_pages_equiv" "$DIR/pgs_tex_pages_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_tex_pages_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_gif_handler_equiv" "$DIR/pgs_gif_handler_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_gif_handler_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_transfer_equiv" "$DIR/pgs_transfer_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_transfer_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_copy_items_equiv" "$DIR/pgs_copy_items_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_copy_items_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_copy_order_equiv" "$DIR/pgs_copy_order_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_copy_order_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_upload_info_equiv" "$DIR/pgs_upload_info_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_upload_info_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_binning_equiv" "$DIR/pgs_binning_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_binning_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_pass_tiling_equiv" "$DIR/pgs_pass_tiling_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_pass_tiling_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_upload_tex0_equiv" "$DIR/pgs_upload_tex0_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_upload_tex0_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_instance_hazard_equiv" "$DIR/pgs_instance_hazard_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_instance_hazard_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_renderer_helpers_equiv" "$DIR/pgs_renderer_helpers_equiv.cpp" "$DIR/pgs_util.o"
	"$DIR/pgs_renderer_helpers_equiv"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $ISA $INC -c "$PGS/gs/pgs_feedback.c" -o "$DIR/pgs_feedback.o"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_feedback_equiv" "$DIR/pgs_feedback_equiv.cpp" "$DIR/pgs_feedback.o" "$DIR/pgs_util.o"
	"$DIR/pgs_feedback_equiv"
	rm -f "$DIR/pgs_feedback.o" "$DIR/pgs_feedback_equiv"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $ISA $INC -c "$PGS/gs/pgs_clut.c" -o "$DIR/pgs_clut.o"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_clut_equiv" "$DIR/pgs_clut_equiv.cpp" "$DIR/pgs_clut.o" "$DIR/pgs_util.o"
	"$DIR/pgs_clut_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_clut_batch_equiv" "$DIR/pgs_clut_batch_equiv.cpp" "$DIR/pgs_clut.o" "$DIR/pgs_util.o"
	"$DIR/pgs_clut_batch_equiv"
	rm -f "$DIR/pgs_clut.o" "$DIR/pgs_clut_equiv" "$DIR/pgs_clut_batch_equiv"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $ISA $INC -c "$PGS/gs/pgs_prim_state.c" -o "$DIR/pgs_prim_state.o"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_prim_state_equiv" "$DIR/pgs_prim_state_equiv.cpp" "$DIR/pgs_prim_state.o"
	"$DIR/pgs_prim_state_equiv"
	rm -f "$DIR/pgs_prim_state.o" "$DIR/pgs_prim_state_equiv"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $ISA $INC -c "$PGS/gs/pgs_texture_policy.c" -o "$DIR/pgs_texture_policy.o"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_texture_policy_equiv" "$DIR/pgs_texture_policy_equiv.cpp" "$DIR/pgs_texture_policy.o"
	"$DIR/pgs_texture_policy_equiv"
	rm -f "$DIR/pgs_texture_policy.o" "$DIR/pgs_texture_policy_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_prim_raster_equiv" "$DIR/pgs_prim_raster_equiv.cpp"
	"$DIR/pgs_prim_raster_equiv"
	rm -f "$DIR/pgs_prim_raster_equiv"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 -ffp-contract=off $ISA $INC -c "$PGS/gs/pgs_rr5_backdrop.c" -o "$DIR/pgs_rr5_backdrop.o"
	$CXX -O2 -std=c++17 -ffp-contract=off $ISA $INC -o "$DIR/pgs_rr5_backdrop_equiv" "$DIR/pgs_rr5_backdrop_equiv.cpp" "$DIR/pgs_rr5_backdrop.o"
	"$DIR/pgs_rr5_backdrop_equiv"
	rm -f "$DIR/pgs_rr5_backdrop.o" "$DIR/pgs_rr5_backdrop_equiv"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 -ffp-contract=off $ISA $INC -c "$PGS/gs/pgs_backbuffer.c" -o "$DIR/pgs_backbuffer.o"
	$CXX -O2 -std=c++17 -ffp-contract=off $ISA $INC -o "$DIR/pgs_backbuffer_equiv" "$DIR/pgs_backbuffer_equiv.cpp" "$DIR/pgs_backbuffer.o"
	"$DIR/pgs_backbuffer_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_shading_scan_equiv" "$DIR/pgs_shading_scan_equiv.cpp" "$DIR/pgs_backbuffer.o"
	"$DIR/pgs_shading_scan_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_instance_runs_equiv" "$DIR/pgs_instance_runs_equiv.cpp" "$DIR/pgs_backbuffer.o"
	"$DIR/pgs_instance_runs_equiv"
	rm -f "$DIR/pgs_backbuffer.o" "$DIR/pgs_backbuffer_equiv" "$DIR/pgs_shading_scan_equiv" "$DIR/pgs_instance_runs_equiv"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $ISA $INC -c "$PGS/gs/pgs_prebuild.c" -o "$DIR/pgs_prebuild.o"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_prebuild_equiv" "$DIR/pgs_prebuild_equiv.cpp" "$DIR/pgs_prebuild.o"
	"$DIR/pgs_prebuild_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_prebuild_lists_equiv" "$DIR/pgs_prebuild_lists_equiv.cpp" "$DIR/pgs_prebuild.o"
	"$DIR/pgs_prebuild_lists_equiv"
	rm -f "$DIR/pgs_prebuild.o" "$DIR/pgs_prebuild_equiv" "$DIR/pgs_prebuild_lists_equiv"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 -ffp-contract=off $ISA $INC -c "$PGS/gs/pgs_scanout.c" -o "$DIR/pgs_scanout.o"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_scanout_equiv" "$DIR/pgs_scanout_equiv.cpp" "$DIR/pgs_scanout.o"
	"$DIR/pgs_scanout_equiv"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_crtc_equiv" "$DIR/pgs_crtc_equiv.cpp" "$DIR/pgs_scanout.o"
	"$DIR/pgs_crtc_equiv"
	$CXX -O2 -std=c++17 -ffp-contract=off $ISA $INC -o "$DIR/pgs_scanout_width_equiv" "$DIR/pgs_scanout_width_equiv.cpp" "$DIR/pgs_scanout.o" -lm
	"$DIR/pgs_scanout_width_equiv"
	$CXX -O2 -std=c++17 -ffp-contract=off $ISA $INC -o "$DIR/pgs_scanout_merge_equiv" "$DIR/pgs_scanout_merge_equiv.cpp" "$DIR/pgs_scanout.o" -lm
	"$DIR/pgs_scanout_merge_equiv"
	rm -f "$DIR/pgs_scanout.o" "$DIR/pgs_scanout_equiv" "$DIR/pgs_crtc_equiv" "$DIR/pgs_scanout_width_equiv" "$DIR/pgs_scanout_merge_equiv"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $ISA $INC -c "$PGS/gs/pgs_palette_memo.c" -o "$DIR/pgs_palette_memo.o"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_palette_memo_equiv" "$DIR/pgs_palette_memo_equiv.cpp" "$DIR/pgs_palette_memo.o"
	"$DIR/pgs_palette_memo_equiv"
	rm -f "$DIR/pgs_palette_memo.o" "$DIR/pgs_palette_memo_equiv"
	rm -f "$DIR/pgs_util.o" "$DIR/pgs_util_equiv" "$DIR/pgs_vram_copy_equiv" "$DIR/pgs_uv_bb_equiv" \
	      "$DIR/pgs_degenerate_equiv" "$DIR/pgs_palette_lines_equiv" "$DIR/pgs_texture_levels_equiv" "$DIR/pgs_texture_rect_equiv" "$DIR/pgs_buffer_rect_equiv" "$DIR/pgs_tex_reads_equiv" "$DIR/pgs_bit_runs_equiv" "$DIR/pgs_tex_pages_equiv" "$DIR/pgs_gif_handler_equiv" "$DIR/pgs_transfer_equiv" "$DIR/pgs_copy_items_equiv" "$DIR/pgs_copy_order_equiv" "$DIR/pgs_upload_info_equiv" "$DIR/pgs_binning_equiv" "$DIR/pgs_pass_tiling_equiv" \
	      "$DIR/pgs_upload_tex0_equiv" "$DIR/pgs_instance_hazard_equiv" "$DIR/pgs_renderer_helpers_equiv"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $ISA $INC -c "$PGS/gs/pgs_page_tracker.c" -o "$DIR/pgs_page_tracker.o"
	$CC -O2 $INC -c "$ROOT/libretro/libretro-common/memmap/memalign.c" -o "$DIR/pgs_memalign.o"
	$CXX -O2 -std=c++17 $ISA $INC -I"$PGS/Granite/util" -o "$DIR/pgs_page_tracker_equiv" \
	    "$DIR/pgs_page_tracker_equiv.cpp" "$DIR/pgs_page_tracker_reference.cpp" \
	    "$DIR/pgs_page_tracker.o" "$DIR/pgs_memalign.o"
	"$DIR/pgs_page_tracker_equiv"
	LRPS2_TEST_PGS_PAGE_TEXTURES=3 "$DIR/pgs_page_tracker_equiv"
	rm -f "$DIR/pgs_page_tracker.o" "$DIR/pgs_memalign.o" "$DIR/pgs_page_tracker_equiv"
	$CC -std=c89 -pedantic -Wall -Wextra -O2 $ISA $INC -c "$PGS/gs/pgs_phase_lut.c" -o "$DIR/pgs_phase_lut.o"
	$CXX -O2 -std=c++17 $ISA $INC -o "$DIR/pgs_phase_lut_equiv" "$DIR/pgs_phase_lut_equiv.cpp" "$DIR/pgs_phase_lut.o"
	"$DIR/pgs_phase_lut_equiv"
	rm -f "$DIR/pgs_phase_lut.o" "$DIR/pgs_phase_lut_equiv"
	"$DIR/pgs_kick_bench" 2500 25
	done
done

# aarch64. The pair kernels have a NEON arm that no lane above can reach --
# x86 takes the SSE4.1 or the scalar body -- so until this ran, the arm the
# core's main target uses was only a claim. The bench is left out: a qemu
# figure would time the emulator, not the target.
if command -v aarch64-linux-gnu-g++ >/dev/null 2>&1 &&
   command -v qemu-aarch64 >/dev/null 2>&1; then
	echo "=== aarch64 (NEON pair kernels) ==="
	command -v aarch64-linux-gnu-gcc >/dev/null 2>&1 &&
		aarch64-linux-gnu-gcc -std=c89 -pedantic -Wall -Wextra -Wno-long-long -O2 $INC \
		    -c "$DIR/pgs_c89_check.c" -o "$DIR/pgs_c89_check.o" &&
		aarch64-linux-gnu-gcc -std=c89 -pedantic -Wall -Wextra -O2 $INC \
		    -c "$DIR/pgs_layout_check_c.c" -o "$DIR/pgs_layout_check_c.o" &&
		rm -f "$DIR/pgs_c89_check.o" "$DIR/pgs_layout_check_c.o"
	for t in pgs_layout_check pgs_vertex_oracle pgs_queue_equiv pgs_prim_record_equiv pgs_parallelogram_equiv; do
		aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_$t" "$DIR/$t.cpp"
		qemu-aarch64 "$DIR/a_$t"
		rm -f "$DIR/a_$t"
	done
	aarch64-linux-gnu-gcc -std=c89 -pedantic -Wall -Wextra -O2 $INC -c "$PGS/gs/pgs_util.c" -o "$DIR/a_pgs_util.o"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_util_equiv" "$DIR/pgs_util_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_util_equiv"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_vram_copy_equiv" "$DIR/pgs_vram_copy_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_vram_copy_equiv" 1500
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_uv_bb_equiv" "$DIR/pgs_uv_bb_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_uv_bb_equiv"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_degenerate_equiv" "$DIR/pgs_degenerate_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_degenerate_equiv"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_palette_lines_equiv" "$DIR/pgs_palette_lines_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_palette_lines_equiv"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_texture_levels_equiv" "$DIR/pgs_texture_levels_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_texture_levels_equiv" 200000
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_texture_rect_equiv" "$DIR/pgs_texture_rect_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_texture_rect_equiv" 200000
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_buffer_rect_equiv" "$DIR/pgs_buffer_rect_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_buffer_rect_equiv" 200000
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_tex_reads_equiv" "$DIR/pgs_tex_reads_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_tex_reads_equiv" 200000
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_bit_runs_equiv" "$DIR/pgs_bit_runs_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_bit_runs_equiv" 50000
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_tex_pages_equiv" "$DIR/pgs_tex_pages_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_tex_pages_equiv" 200000
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_gif_handler_equiv" "$DIR/pgs_gif_handler_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_gif_handler_equiv" 300000
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_transfer_equiv" "$DIR/pgs_transfer_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_transfer_equiv" 300000
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_copy_items_equiv" "$DIR/pgs_copy_items_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_copy_items_equiv" 1000
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_copy_order_equiv" "$DIR/pgs_copy_order_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_copy_order_equiv" 5000
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_upload_info_equiv" "$DIR/pgs_upload_info_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_upload_info_equiv" 200000
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_binning_equiv" "$DIR/pgs_binning_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_binning_equiv" 200000
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_pass_tiling_equiv" "$DIR/pgs_pass_tiling_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_pass_tiling_equiv"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_upload_tex0_equiv" "$DIR/pgs_upload_tex0_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_upload_tex0_equiv" 4
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_instance_hazard_equiv" "$DIR/pgs_instance_hazard_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_instance_hazard_equiv"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_renderer_helpers_equiv" "$DIR/pgs_renderer_helpers_equiv.cpp" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_renderer_helpers_equiv"
	aarch64-linux-gnu-gcc -std=c89 -pedantic -Wall -Wextra -O2 $INC -c "$PGS/gs/pgs_feedback.c" -o "$DIR/a_pgs_feedback.o"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_feedback_equiv" "$DIR/pgs_feedback_equiv.cpp" "$DIR/a_pgs_feedback.o" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_feedback_equiv" 100000
	rm -f "$DIR/a_pgs_feedback.o" "$DIR/a_pgs_feedback_equiv"
	aarch64-linux-gnu-gcc -std=c89 -pedantic -Wall -Wextra -O2 $INC -c "$PGS/gs/pgs_clut.c" -o "$DIR/a_pgs_clut.o"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_clut_equiv" "$DIR/pgs_clut_equiv.cpp" "$DIR/a_pgs_clut.o" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_clut_equiv" 60000
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_clut_batch_equiv" "$DIR/pgs_clut_batch_equiv.cpp" "$DIR/a_pgs_clut.o" "$DIR/a_pgs_util.o"
	qemu-aarch64 "$DIR/a_pgs_clut_batch_equiv" 50000
	rm -f "$DIR/a_pgs_clut.o" "$DIR/a_pgs_clut_equiv" "$DIR/a_pgs_clut_batch_equiv"
	aarch64-linux-gnu-gcc -std=c89 -pedantic -Wall -Wextra -O2 $INC -c "$PGS/gs/pgs_prim_state.c" -o "$DIR/a_pgs_prim_state.o"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_prim_state_equiv" "$DIR/pgs_prim_state_equiv.cpp" "$DIR/a_pgs_prim_state.o"
	qemu-aarch64 "$DIR/a_pgs_prim_state_equiv" 200000
	rm -f "$DIR/a_pgs_prim_state.o" "$DIR/a_pgs_prim_state_equiv"
	aarch64-linux-gnu-gcc -std=c89 -pedantic -Wall -Wextra -O2 $INC -c "$PGS/gs/pgs_texture_policy.c" -o "$DIR/a_pgs_texture_policy.o"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_texture_policy_equiv" "$DIR/pgs_texture_policy_equiv.cpp" "$DIR/a_pgs_texture_policy.o"
	qemu-aarch64 "$DIR/a_pgs_texture_policy_equiv" 200000
	rm -f "$DIR/a_pgs_texture_policy.o" "$DIR/a_pgs_texture_policy_equiv"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_prim_raster_equiv" "$DIR/pgs_prim_raster_equiv.cpp"
	qemu-aarch64 "$DIR/a_pgs_prim_raster_equiv" 200000
	rm -f "$DIR/a_pgs_prim_raster_equiv"
	aarch64-linux-gnu-gcc -std=c89 -pedantic -Wall -Wextra -O2 -ffp-contract=off $INC -c "$PGS/gs/pgs_rr5_backdrop.c" -o "$DIR/a_pgs_rr5_backdrop.o"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -ffp-contract=off -static $INC -o "$DIR/a_pgs_rr5_backdrop_equiv" "$DIR/pgs_rr5_backdrop_equiv.cpp" "$DIR/a_pgs_rr5_backdrop.o"
	qemu-aarch64 "$DIR/a_pgs_rr5_backdrop_equiv" 100000
	rm -f "$DIR/a_pgs_rr5_backdrop.o" "$DIR/a_pgs_rr5_backdrop_equiv"
	aarch64-linux-gnu-gcc -std=c89 -pedantic -Wall -Wextra -O2 -ffp-contract=off $INC -c "$PGS/gs/pgs_backbuffer.c" -o "$DIR/a_pgs_backbuffer.o"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -ffp-contract=off -static $INC -o "$DIR/a_pgs_backbuffer_equiv" "$DIR/pgs_backbuffer_equiv.cpp" "$DIR/a_pgs_backbuffer.o"
	qemu-aarch64 "$DIR/a_pgs_backbuffer_equiv" 50000
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_shading_scan_equiv" "$DIR/pgs_shading_scan_equiv.cpp" "$DIR/a_pgs_backbuffer.o"
	qemu-aarch64 "$DIR/a_pgs_shading_scan_equiv" 50000
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_instance_runs_equiv" "$DIR/pgs_instance_runs_equiv.cpp" "$DIR/a_pgs_backbuffer.o"
	qemu-aarch64 "$DIR/a_pgs_instance_runs_equiv" 30000
	rm -f "$DIR/a_pgs_backbuffer.o" "$DIR/a_pgs_backbuffer_equiv" "$DIR/a_pgs_shading_scan_equiv" "$DIR/a_pgs_instance_runs_equiv"
	aarch64-linux-gnu-gcc -std=c89 -pedantic -Wall -Wextra -O2 $INC -c "$PGS/gs/pgs_prebuild.c" -o "$DIR/a_pgs_prebuild.o"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_prebuild_equiv" "$DIR/pgs_prebuild_equiv.cpp" "$DIR/a_pgs_prebuild.o"
	qemu-aarch64 "$DIR/a_pgs_prebuild_equiv"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_prebuild_lists_equiv" "$DIR/pgs_prebuild_lists_equiv.cpp" "$DIR/a_pgs_prebuild.o"
	qemu-aarch64 "$DIR/a_pgs_prebuild_lists_equiv"
	rm -f "$DIR/a_pgs_prebuild.o" "$DIR/a_pgs_prebuild_equiv" "$DIR/a_pgs_prebuild_lists_equiv"
	aarch64-linux-gnu-gcc -std=c89 -pedantic -Wall -Wextra -O2 -ffp-contract=off $INC -c "$PGS/gs/pgs_scanout.c" -o "$DIR/a_pgs_scanout.o"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_scanout_equiv" "$DIR/pgs_scanout_equiv.cpp" "$DIR/a_pgs_scanout.o"
	qemu-aarch64 "$DIR/a_pgs_scanout_equiv" 200000
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_crtc_equiv" "$DIR/pgs_crtc_equiv.cpp" "$DIR/a_pgs_scanout.o"
	qemu-aarch64 "$DIR/a_pgs_crtc_equiv" 200000
	aarch64-linux-gnu-g++ -O2 -std=c++17 -ffp-contract=off -static $INC -o "$DIR/a_pgs_scanout_width_equiv" "$DIR/pgs_scanout_width_equiv.cpp" "$DIR/a_pgs_scanout.o" -lm
	qemu-aarch64 "$DIR/a_pgs_scanout_width_equiv" 200000
	aarch64-linux-gnu-g++ -O2 -std=c++17 -ffp-contract=off -static $INC -o "$DIR/a_pgs_scanout_merge_equiv" "$DIR/pgs_scanout_merge_equiv.cpp" "$DIR/a_pgs_scanout.o" -lm
	qemu-aarch64 "$DIR/a_pgs_scanout_merge_equiv" 200000
	rm -f "$DIR/a_pgs_scanout.o" "$DIR/a_pgs_scanout_equiv" "$DIR/a_pgs_crtc_equiv" "$DIR/a_pgs_scanout_width_equiv" "$DIR/a_pgs_scanout_merge_equiv"
	aarch64-linux-gnu-gcc -std=c89 -pedantic -Wall -Wextra -O2 $INC -c "$PGS/gs/pgs_palette_memo.c" -o "$DIR/a_pgs_palette_memo.o"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_palette_memo_equiv" "$DIR/pgs_palette_memo_equiv.cpp" "$DIR/a_pgs_palette_memo.o"
	qemu-aarch64 "$DIR/a_pgs_palette_memo_equiv" 500
	rm -f "$DIR/a_pgs_palette_memo.o" "$DIR/a_pgs_palette_memo_equiv"
	rm -f "$DIR/a_pgs_util.o" "$DIR/a_pgs_util_equiv" "$DIR/a_pgs_vram_copy_equiv" "$DIR/a_pgs_uv_bb_equiv" \
	      "$DIR/a_pgs_degenerate_equiv" "$DIR/a_pgs_palette_lines_equiv" "$DIR/a_pgs_texture_levels_equiv" "$DIR/a_pgs_texture_rect_equiv" "$DIR/a_pgs_buffer_rect_equiv" "$DIR/a_pgs_tex_reads_equiv" "$DIR/a_pgs_bit_runs_equiv" "$DIR/a_pgs_tex_pages_equiv" "$DIR/a_pgs_gif_handler_equiv" "$DIR/a_pgs_transfer_equiv" "$DIR/a_pgs_copy_items_equiv" "$DIR/a_pgs_copy_order_equiv" "$DIR/a_pgs_upload_info_equiv" "$DIR/a_pgs_binning_equiv" "$DIR/a_pgs_pass_tiling_equiv" \
	      "$DIR/a_pgs_upload_tex0_equiv" "$DIR/a_pgs_instance_hazard_equiv" "$DIR/a_pgs_renderer_helpers_equiv"
	aarch64-linux-gnu-gcc -std=c89 -pedantic -Wall -Wextra -O2 $INC -c "$PGS/gs/pgs_page_tracker.c" -o "$DIR/a_pgs_page_tracker.o"
	aarch64-linux-gnu-gcc -O2 $INC -c "$ROOT/libretro/libretro-common/memmap/memalign.c" -o "$DIR/a_pgs_memalign.o"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -I"$PGS/Granite/util" -o "$DIR/a_pgs_page_tracker_equiv" \
	    "$DIR/pgs_page_tracker_equiv.cpp" "$DIR/pgs_page_tracker_reference.cpp" \
	    "$DIR/a_pgs_page_tracker.o" "$DIR/a_pgs_memalign.o"
	qemu-aarch64 "$DIR/a_pgs_page_tracker_equiv"
	LRPS2_TEST_PGS_PAGE_TEXTURES=3 qemu-aarch64 "$DIR/a_pgs_page_tracker_equiv"
	rm -f "$DIR/a_pgs_page_tracker.o" "$DIR/a_pgs_memalign.o" "$DIR/a_pgs_page_tracker_equiv"
	aarch64-linux-gnu-gcc -std=c89 -pedantic -Wall -Wextra -O2 $INC -c "$PGS/gs/pgs_phase_lut.c" -o "$DIR/a_pgs_phase_lut.o"
	aarch64-linux-gnu-g++ -O2 -std=c++17 -static $INC -o "$DIR/a_pgs_phase_lut_equiv" "$DIR/pgs_phase_lut_equiv.cpp" "$DIR/a_pgs_phase_lut.o"
	qemu-aarch64 "$DIR/a_pgs_phase_lut_equiv"
	rm -f "$DIR/a_pgs_phase_lut.o" "$DIR/a_pgs_phase_lut_equiv"
else
	echo
	echo "skipping aarch64 lane (no cross toolchain or qemu)"
fi
