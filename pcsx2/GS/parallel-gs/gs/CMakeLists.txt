# SPDX-FileCopyrightText: 2024 Arntzen Software AS
# SPDX-FileContributor: Hans-Kristian Arntzen
# SPDX-FileContributor: Runar Heyer
# SPDX-License-Identifier: LGPL-3.0+

add_library(parallel-gs STATIC
        gs_registers.h
        gs_register_addr.h
        pgs_gs.c pgs_gs_draw.c pgs_gs_gif.c pgs_gs_kick.inc pgs_gs.h
        pgs_util.c pgs_util.h pgs_feedback.c pgs_feedback.h pgs_palette_memo.c pgs_palette_memo.h pgs_clut.c pgs_clut.h pgs_prim_state.c pgs_prim_state.h pgs_texture_policy.c pgs_texture_policy.h pgs_prim_raster.h pgs_rr5_backdrop.c pgs_rr5_backdrop.h pgs_backbuffer.c pgs_backbuffer.h pgs_scanout.c pgs_scanout.h pgs_dispatch.c pgs_dispatch.h pgs_bind.c pgs_bind.h pgs_scratch.c pgs_scratch.h pgs_upload_queue.c pgs_upload_queue.h
 pgs_copy.h pgs_render_pass.h pgs_prebuild.c pgs_prebuild.h pgs_scanout_images.c pgs_scanout_images.h pgs_upload_ring.c pgs_upload_ring.h pgs_scratch_pool.c pgs_scratch_pool.h
        shaders/slangmosh.h shaders/slangmosh.c
        pgs_page_tracker.c pgs_page_tracker.h
        pgs_phase_lut.c pgs_phase_lut.h
        pgs_renderer.c pgs_renderer_build.c pgs_renderer_scanout.c
        pgs_renderer_upscaler.c pgs_upscaler.c pgs_upscaler.h pgs_renderer.h)
target_compile_options(parallel-gs PRIVATE ${PARALLEL_GS_C_FLAGS})
# No multiply-adds fused behind the code's back (GCC and clang fuse by
# default in C), so it rounds the same everywhere, as in the static Makefile.
if(NOT MSVC)
	target_compile_options(parallel-gs PRIVATE -ffp-contract=off)
endif()
target_link_libraries(parallel-gs PUBLIC granite-vulkan)
target_include_directories(parallel-gs PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# (its C reaches libretro-common: boolean.h, compat/intrinsics.h)
target_include_directories(parallel-gs PRIVATE ${CMAKE_SOURCE_DIR}/libretro/libretro-common/include)

# The profiler header lives in the emulator tree, not this vendored one. Only
# reach for it when the profiler is actually being built, so the library keeps
# its own include set in every normal build.
if(PROFILER)
	target_include_directories(parallel-gs PRIVATE ${CMAKE_SOURCE_DIR})
	target_compile_definitions(parallel-gs PRIVATE ENABLE_PCSX2_PROFILER)
endif()
