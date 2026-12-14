#include <cstdio>
#include <cfloat>
// SPDX-FileCopyrightText: 2024 Arntzen Software AS
// SPDX-FileContributor: Hans-Kristian Arntzen
// SPDX-FileContributor: Runar Heyer
// SPDX-License-Identifier: LGPL-3.0+

#include "page_tracker.hpp"
/* See gs_renderer.cpp: only reach into the emulator tree when profiling. */
#ifdef ENABLE_PCSX2_PROFILER
#include "pcsx2/Profiler.h"
#else
#define PROFILE_SCOPE(z) do {} while (0)
#endif
#include "gs_interface.hpp"
#include "gs_util.hpp"
#include "shaders/swizzle_utils.h"
#include "pgs_vertex_kernels.h"

namespace ParallelGS
{
/* The GS interface as the page tracker's host (pgs_page_tracker.h): its
 * private calls, through the C's table. An image crosses as a raw
 * pointer holding one reference: adopted back into a handle here. */
struct PageTrackerHostGlue
{
	static GSInterface &of(void *ctx) { return *static_cast<GSInterface *>(ctx); }
	static void flush(void *ctx, uint32_t flags, pgs_flush_reason reason)
	{
		of(ctx).flush(flags, static_cast<FlushReason>(reason));
	}
	static void sync_host_vram_page(void *ctx, uint32_t page, uint32_t block_mask)
	{
		of(ctx).sync_host_vram_page(page, block_mask);
	}
	static void sync_vram_host_page(void *ctx, uint32_t page) { of(ctx).sync_vram_host_page(page); }
	static void sync_shadow_page(void *ctx, uint32_t page) { of(ctx).sync_shadow_page(page); }
	static void invalidate_texture_hash(void *ctx, uint64_t hash, int clut)
	{
		of(ctx).invalidate_texture_hash(hash, clut != 0);
	}
	static void forget_in_render_pass_memoization(void *ctx) { of(ctx).forget_in_render_pass_memoization(); }
	static void recycle_image(void *ctx, void *image)
	{
		of(ctx).recycle_image_handle(Vulkan::ImageHandle(static_cast<Vulkan::Image *>(image)));
	}
	static void release_image(void *ctx, void *image)
	{
		(void)ctx;
		Vulkan::ImageHandle adopted(static_cast<Vulkan::Image *>(image));
	}
	static void forget_short_term_textures(void *ctx) { of(ctx).forget_short_term_textures(); }
	static uint64_t query_timeline(void *ctx) { return of(ctx).query_timeline(); }
	static void mark_texture_state_dirty_with_flush(void *ctx) { of(ctx).mark_texture_state_dirty_with_flush(); }
};

pgs_page_tracker_host gs_interface_page_tracker_host(GSInterface &cb)
{
	pgs_page_tracker_host h;
	h.ctx = &cb;
	h.flush = PageTrackerHostGlue::flush;
	h.sync_host_vram_page = PageTrackerHostGlue::sync_host_vram_page;
	h.sync_vram_host_page = PageTrackerHostGlue::sync_vram_host_page;
	h.sync_shadow_page = PageTrackerHostGlue::sync_shadow_page;
	h.invalidate_texture_hash = PageTrackerHostGlue::invalidate_texture_hash;
	h.forget_in_render_pass_memoization = PageTrackerHostGlue::forget_in_render_pass_memoization;
	h.recycle_image = PageTrackerHostGlue::recycle_image;
	h.release_image = PageTrackerHostGlue::release_image;
	h.forget_short_term_textures = PageTrackerHostGlue::forget_short_term_textures;
	h.query_timeline = PageTrackerHostGlue::query_timeline;
	h.mark_texture_state_dirty_with_flush = PageTrackerHostGlue::mark_texture_state_dirty_with_flush;
	return h;
}



GSInterface::GSInterface()
	: tracker(*this), renderer(tracker)
{
	setup_handlers();
	reset_context_state_registers();

	// Ensure that default states will trigger a dirty flag.
	render_pass.instances[0].frame.desc.PSM = 0x3f;
	render_pass.instances[0].zbuf.desc.PSM = 0x7;
}

void GSInterface::reset_context_state()
{
	flush();
	reset_context_state_registers();
}

void GSInterface::reset_context_state_registers()
{
	registers = {};
	for (GIFPath &p : paths)
		p = {};
	reset_vertex_queue();
	clobber_register_state();
}

void GSInterface::stop_compilation_tasks()
{
	renderer.stop_compilation_tasks();
}

GSInterface::~GSInterface()
{
	rr5_render_cache_destroy(field_context_cache);
}

ContextState &GSInterface::rendering_context_derived(uint32_t index)
{
	return *static_cast<ContextState *>(rr5_render_cache_view(
		field_context_cache, &registers.ctx[index], index));
}

const ContextState &GSInterface::rendering_context_derived(uint32_t index) const
{
	return *static_cast<const ContextState *>(rr5_render_cache_view(
		field_context_cache, const_cast<ContextState *>(&registers.ctx[index]), index));
}
bool GSInterface::init(Vulkan::Device *device, const GSOptions &options)
{
	vram_size = options.vram_size;
	field_display_width = options.field_display_width;
	field_display_mode = options.field_display_mode;

	if (field_display_width || field_display_mode)
	{
		if (vram_size != 8388608u || (field_display_width != 640 && field_display_width != 720) ||
		    (field_display_mode != 1 && field_display_mode != 2))
			return false;
		field_context_cache = rr5_render_cache_create(field_display_width, field_display_mode);
		if (!field_context_cache)
			return false;
		field_context_views.reset(new (std::nothrow) ContextState[2]);
		if (!field_context_views)
			return false;
		field_context_cache->view[0] = &field_context_views[0];
		field_context_cache->view[1] = &field_context_views[1];
	}
	uint32_t num_pages = vram_size / PageSize;
	if (!tracker.set_num_pages(num_pages, MaxTextures))
		return false;
	uint32_t num_pages_u32 = (num_pages + 31) / 32;
	sync_host_vram_blocks.resize(num_pages * PGS_BLOCKS_PER_PAGE / 32);
	sync_vram_host_pages.resize(num_pages_u32);
	/* (a block or a page each, at most every block of local memory) */
	block_buffer.reserve(size_t(num_pages) * PGS_BLOCKS_PER_PAGE);
	/* (a render pass takes at most MaxStateVectors) */
	render_pass.state_vectors.reserve(MaxStateVectors);
	render_pass.state_vector_map.reserve(MaxStateVectors);
	/* (and at most MaxTextures textures) */
	render_pass.held_images.reserve(MaxTextures);
	render_pass.tex_infos.reserve(MaxTextures);
	render_pass.tex_sources.reserve(MaxTextures);
	render_pass.texture_map.reserve(MaxTextures);
	/* (a transfer's packets, gathered until it is whole: room for all of
	 * local memory's) */
	transfer_state.host_to_local_payload.reserve(vram_size / sizeof(uint64_t));
	/* (a readback read in parts, held until it is read: at most
	 * the selected VRAM size) */
	if (!transfer_state.fifo_readback.reserve(vram_size))
		return false;

	if (!renderer.init(device, options))
		return false;

	set_super_sampling_rate(options.super_sampling,
	                        options.ordered_super_sampling,
	                        options.super_sampled_textures);
	renderer.kick_compilation_tasks(&options, sampling_rate_x_log2, sampling_rate_y_log2);

	renderer.reserve_primitive_buffers(MaxPrimitivesPerFlush);
	render_pass.positions = renderer.get_reserved_vertex_positions();
	render_pass.attributes = renderer.get_reserved_vertex_attributes();
	render_pass.prim = renderer.get_reserved_primitive_attributes();
	return true;
}

void GSInterface::set_super_sampling_rate(SuperSampling super_sampling,
                                          bool ordered_grid, bool super_sampled_textures_)
{
	super_sampled_textures = super_sampled_textures_;
	super_sampling = SuperSampling(std::min<uint32_t>(
			uint32_t(super_sampling), uint32_t(renderer.get_max_supported_super_sampling())));

	switch (super_sampling)
	{
	case SuperSampling::X1:
		sampling_rate_x_log2 = 0;
		sampling_rate_y_log2 = 0;
		super_sampled_textures = false;
		break;

	case SuperSampling::X2:
		sampling_rate_x_log2 = 0;
		sampling_rate_y_log2 = 1;
		break;

	case SuperSampling::X4:
		if (ordered_grid)
		{
			sampling_rate_x_log2 = 1;
			sampling_rate_y_log2 = 1;
		}
		else
		{
			sampling_rate_x_log2 = 0;
			sampling_rate_y_log2 = 2;
		}
		break;

	case SuperSampling::X8:
		sampling_rate_x_log2 = 1;
		sampling_rate_y_log2 = 2;
		break;

	case SuperSampling::X16:
		if (ordered_grid)
		{
			sampling_rate_x_log2 = 2;
			sampling_rate_y_log2 = 2;
		}
		else
		{
			sampling_rate_x_log2 = 1;
			sampling_rate_y_log2 = 3;
		}
		break;

	case SuperSampling::X32:
		// Ordered 4x8: four columns of samples across, eight rows down.
		// Feeds a 4x scanout of a field-rendered game at the full field
		// height, and a 4x scanout of a progressive one with two rows
		// of samples per output row.
		sampling_rate_x_log2 = 2;
		sampling_rate_y_log2 = 3;
		break;
	}

	super_sampled_copies = sampling_rate_y_log2 != 0 && !super_sampled_textures;
	renderer.invalidate_super_sampling_state(sampling_rate_x_log2, sampling_rate_y_log2, super_sampled_copies);
	renderer.kick_compilation_tasks(nullptr, sampling_rate_x_log2, sampling_rate_y_log2);
}

static bool write_mask_is_16bit_channel_slice(uint32_t psm, uint32_t color_mask)
{
	// Only accept all or nothing masking, which is probably a case where game does not intend channel shuffle.
	if (psm != PSMCT32 && psm != PSMCT24 && psm != PSMZ32 && psm != PSMZ24)
	{
		uint32_t fb_mask = color_mask & 0xf8f8f8;
		if (fb_mask != 0xf8f8f8 && fb_mask != 0)
			return true;
	}

	return false;
}

void GSInterface::flush_render_pass(FlushReason reason)
{
	ParallelGS::RenderPass rp = {};

	if (render_pass.primitive_count)
	{
		rp.num_primitives = render_pass.primitive_count;

		rp.states = render_pass.state_vectors.data();
		rp.num_states = render_pass.state_vectors.size();
		rp.allow_blend_demote = hacks.allow_blend_demote;

		rp.textures = render_pass.tex_infos.data();
		rp.num_textures = render_pass.tex_infos.size();

		uint32_t binning_cost = 0;

		// It's possible the last RP instance was added, but there are no primitives yet, since
		// we ended up flushing before we could expand the BB: its BB is still the empty one,
		// and no size is taken from it.
		rp.num_instances = render_pass.num_instances;
		if (render_pass.instances[rp.num_instances - 1].bb.z < 0)
			rp.num_instances--;
		assert(rp.num_instances);

		for (uint32_t i = 0; i < rp.num_instances; i++)
		{
			RenderPassState::Instance &inst = render_pass.instances[i];
			uint32_t tile_width = ((inst.bb.z - inst.bb.x) >> PGS_FB_SWIZZLE_WIDTH_LOG2) + 1;
			uint32_t tile_height = ((inst.bb.w - inst.bb.y) >> PGS_FB_SWIZZLE_HEIGHT_LOG2) + 1;
			binning_cost += tile_width * tile_height * rp.num_primitives;
		}

		// Somewhat arbitrary. Try to balance binning load.
		if (binning_cost < 10 * 1000)
			rp.coarse_tile_size_log2 = 3;
		else if (binning_cost < 10 * 1000 * 1000)
			rp.coarse_tile_size_log2 = 4;
		else if (binning_cost < 100 * 1000 * 1000)
			rp.coarse_tile_size_log2 = 5;
		else
			rp.coarse_tile_size_log2 = 6;

		if (sampling_rate_y_log2 != 0 && rp.coarse_tile_size_log2 > 3)
			rp.coarse_tile_size_log2 -= 1;

		for (uint32_t i = 0; i < rp.num_instances; i++)
		{
			RenderPassState::Instance &inst = render_pass.instances[i];
			uint32_t coarse_tiles_width = ((inst.bb.z - inst.bb.x) >> rp.coarse_tile_size_log2) + 1;
			uint32_t coarse_tiles_height = ((inst.bb.w - inst.bb.y) >> rp.coarse_tile_size_log2) + 1;

			// Try to avoid overflowing the 64 MiB sub-allocation limit in Granite when
			// allocating binning list.
			// Just a mild performance optimization, will still work without this heuristic.
			// TODO: Maybe expose something in Granite to make this less hard-coded.
			VkDeviceSize primitive_list_size = coarse_tiles_width * coarse_tiles_height * rp.num_primitives * sizeof(uint16_t);
			while (primitive_list_size > 48 * 1024 * 1024)
			{
				rp.coarse_tile_size_log2 += 1;
				primitive_list_size /= 4;
			}
		}


		for (uint32_t i = 0; i < rp.num_instances; i++)
		{
			RenderPassState::Instance &inst = render_pass.instances[i];
			RenderPass::Instance &pass = rp.instances[i];

			assert(inst.bb.x <= inst.bb.z && inst.bb.y <= inst.bb.w);
			assert(inst.bb.x >= 0 && inst.bb.y >= 0);
			assert(inst.bb.z < 2048 && inst.bb.w < 2048);

			pass.fb.frame = inst.frame;
			pass.fb.z = inst.zbuf;
			assert(inst.bb.z < std::max<int>(1, pass.fb.frame.desc.FBW) * PGS_BUFFER_WIDTH_SCALE);

			pass.base_x = inst.bb.x;
			pass.base_y = inst.bb.y;
			pass.coarse_tiles_width = ((inst.bb.z - inst.bb.x) >> rp.coarse_tile_size_log2) + 1;
			pass.coarse_tiles_height = ((inst.bb.w - inst.bb.y) >> rp.coarse_tile_size_log2) + 1;

			// This should be possible to vary based on dynamic usage.
			// If there are only trivial UI passes, we should make it single-sampled.
			pass.sampling_rate_x_log2 = sampling_rate_x_log2;
			pass.sampling_rate_y_log2 = sampling_rate_y_log2;

			// Any FBMASK that masks more than the global mask must be demoted from OPAQUE.
			pass.opaque_fbmask = ~inst.color_write_mask;
			pass.channel_shuffle = inst.has_channel_shuffle ||
			                       write_mask_is_16bit_channel_slice(inst.frame.desc.PSM, inst.color_write_mask);

			// If we're super sampling textures, we can avoid a ton of common SSAA issues which
			// arise when doing single-sampled textures resolving on top of super-sampled framebuffer data.
			// If we're rendering field aware upscaling, we essentially need to force super-sampling everywhere all the time.
			if (!render_pass.field_aware_rendering &&
			    (!super_sampled_textures || !render_pass.tex_infos_has_super_samples))
			{
				// This case is to handle certain channel shuffling effects which render with 16-bit over a 32-bit FB
				// using 0x3fff FBMSK. This ends up slicing the green channel and trying to resolve super-sampling in 16-bit
				// domain leads to bogus results.
				// If a channel is considered "odd" w.r.t. masking, force single-sampled rendering.
				// Don't apply this fixup for 24/32-bit bpp, since there are no reasonable shuffle effects
				// that operate on those bit-depths. Try to avoid false positives.
				if ((sampling_rate_x_log2 || sampling_rate_y_log2) && pass.channel_shuffle)
				{
					pass.sampling_rate_x_log2 = 0;
					pass.sampling_rate_y_log2 = 0;
				}
				else if (inst.z_feedback)
				{
					// If we're doing Z-feedback effects, it's not safe to run super-sampled since there are too many glitches in play
					// for it to be viable. When super-sampled Z is converted to color, then downsampled, there will be bleeding
					// across geometry, and we have no way of resolving this other than forwarding super-sampled textures
					// everywhere.
					pass.sampling_rate_x_log2 = 0;
					pass.sampling_rate_y_log2 = 0;
				}
				else if (inst.z_write && inst.zbuf.desc.page(vram_size) == inst.frame.desc.page(vram_size))
				{
					// If we're doing color/Z aliasing like this, we're not doing normal rendering,
					// and any super sampling state is likely to get clobbered hard either way.
					// There's no useful use case for rendering 3D with this configuration,
					// so be careful and just disable SSAA.
					pass.sampling_rate_x_log2 = 0;
					pass.sampling_rate_y_log2 = 0;
				}
			}

			pass.z_sensitive = inst.z_sensitive;
			pass.z_write = inst.z_write;
		}

		rp.feedback_mode = render_pass.feedback_mode;
		rp.feedback_texture_psm = render_pass.feedback_psm;
		rp.feedback_texture_cpsm = render_pass.feedback_cpsm;

		// Affects shader variants.
		rp.has_aa1 = render_pass.has_aa1;
		rp.has_scanmsk = render_pass.has_scanmsk;

		rp.label_key = render_pass.label_key++;
		rp.flush_reason = reason;
		//////

		renderer.flush_rendering(rp);

		// Need to call this after flush rendering to ensure that the images
		// have been cached properly.
		promote_render_pass_to_backbuffer(rp);
	}

	// If we used memoization of CLUT and ended on an old instance, we need to notify the renderer
	// so it uses the current index as read input to future updates.
	renderer.rewind_clut_instance(render_pass.clut_instance);
	render_pass.latest_clut_instance = render_pass.clut_instance;

	render_pass.held_images.clear();
	render_pass.texture_map.clear();
	render_pass.tex_infos.clear();
	render_pass.tex_infos_has_super_samples = false;
	render_pass.tex_sources.clear();
	render_pass.forwarded_palette_lines = UINT32_MAX;
	render_pass.state_vector_map.clear();
	render_pass.state_vectors.clear();
	render_pass.primitive_count = 0;
	render_pass.pending_palette_updates = 0;

	RenderPassState::Instance instance = render_pass.instances[render_pass.current_instance];

	render_pass.instances[0] = {};
	render_pass.num_instances = 1;
	render_pass.current_instance = 0;
	RenderPassState::Instance &inst = render_pass.instances[0];
	inst.frame = instance.frame;
	inst.zbuf = instance.zbuf;
	inst.fb_page_width_log2 = instance.fb_page_width_log2;
	inst.fb_page_height_log2 = instance.fb_page_height_log2;
	inst.z_page_width_log2 = instance.z_page_width_log2;
	inst.z_page_height_log2 = instance.z_page_height_log2;

	render_pass.last_triangle_is_parallelogram_candidate = false;
	render_pass.feedback_mode = RenderPass::Feedback::None;
	render_pass.has_aa1 = false;
	render_pass.has_scanmsk = false;
	render_pass.has_hazardous_short_term_texture_caching = false;
	render_pass.has_optimized_short_term_texture_caching = false;
	state_tracker.dirty_flags = STATE_DIRTY_ALL_BITS;
	//state_tracker.current_copy_cache_hazard_counter = 0;

	renderer.reserve_primitive_buffers(MaxPrimitivesPerFlush);
	render_pass.positions = renderer.get_reserved_vertex_positions();
	render_pass.attributes = renderer.get_reserved_vertex_attributes();
	render_pass.prim = renderer.get_reserved_primitive_attributes();
}

void GSInterface::flush(PageTrackerFlushFlags flags, FlushReason reason)
{
	if ((flags & PAGE_TRACKER_FLUSH_HOST_VRAM_SYNC_BIT) != 0)
	{
		block_buffer.clear();
		for (size_t i = 0, n = sync_host_vram_blocks.size(); i < n; i++)
		{
			Util::for_each_bit(sync_host_vram_blocks[i], [i, this](uint32_t bit) {
				block_buffer.push_back(i * 32 + bit);
			});
			sync_host_vram_blocks[i] = 0;
		}

		if (!block_buffer.empty())
			renderer.flush_host_vram_copy(block_buffer.data(), block_buffer.size());
	}

	if ((flags & PAGE_TRACKER_FLUSH_COPY_BIT) != 0)
	{
		if ((flags & (PAGE_TRACKER_FLUSH_CACHE_BIT | PAGE_TRACKER_FLUSH_FB_BIT | PAGE_TRACKER_FLUSH_WRITE_BACK_BIT)) != 0)
		{
			renderer.flush_transfer();
		}
		else
		{
			// If we're not flushing anything beyond copies, it means we're just resolving a WAW hazard internally.
			renderer.transfer_overlap_barrier();
		}
	}

	if ((flags & PAGE_TRACKER_FLUSH_CACHE_BIT) != 0)
	{
		renderer.flush_cache_upload();
		// VRAM may have changed, so need to reset memoization state.
		render_pass.num_memoized_palettes = 0;
	}

	if ((flags & PAGE_TRACKER_FLUSH_FB_BIT) != 0)
		flush_render_pass(reason);

	if ((flags & PAGE_TRACKER_FLUSH_WRITE_BACK_BIT) != 0)
	{
		block_buffer.clear();
		for (size_t i = 0, n = sync_vram_host_pages.size(); i < n; i++)
		{
			Util::for_each_bit(sync_vram_host_pages[i], [i, this](uint32_t bit) {
				block_buffer.push_back(i * 32 + bit);
			});
			sync_vram_host_pages[i] = 0;
		}

		if (!block_buffer.empty())
			renderer.flush_readback(block_buffer.data(), block_buffer.size());
	}

	// For pressure flushes, we need to ensure GPU is kicked.
	if (reason == FlushReason::PressureFlush)
	{
		uint64_t value = tracker.mark_submission_timeline();
		renderer.flush_submit(value);
	}
}

void GSInterface::sync_host_vram_page(uint32_t page_index, uint32_t block_mask)
{
	sync_host_vram_blocks[page_index] |= block_mask;
}

void GSInterface::sync_vram_host_page(uint32_t page_index)
{
	sync_vram_host_pages[page_index / 32] |= 1u << (page_index & 31);
}

void GSInterface::sync_shadow_page(uint32_t page_index)
{
	renderer.mark_shadow_page_sync(page_index);
}

/* A float rounded to float at every step even where the FPU keeps more
 * (x87), so no wider intermediate decides a texel. */
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD != 0
#define PGS_STEP_FLOAT volatile float
#else
#define PGS_STEP_FLOAT float
#endif

/* The texel column a horizontal line puts on each of the pixels 0 to 7,
 * for a line from x = 0 with U u0 to x1 (1/16 pixel) with U u1 (1/16
 * texel), stepped the way the software rasterizer steps it: the start
 * truncated to 16.16, plus a step per pixel, U's rate as a float
 * truncated to 16.16 and to 21 significant bits. Returns 0 for a
 * coordinate below the texture. */
static int pgs_line_texels(int32_t x1, uint32_t u0, uint32_t u1, uint32_t *texels)
{
	PGS_STEP_FLOAT t0 = (float)(int32_t)(u0 << 12);
	PGS_STEP_FLOAT t1 = (float)(int32_t)(u1 << 12);
	PGS_STEP_FLOAT du = t1 - t0;
	PGS_STEP_FLOAT dx = (float)x1 * (1.0f / (float)PGS_SUBPIXELS);
	PGS_STEP_FLOAT dt = du / dx;
	const int32_t base = (int32_t)t0;
	int32_t sign = 0;
	int32_t step;
	float stepf;
	uint32_t bits;
	uint32_t k;

	if (!(dt > -134217728.0f && dt < 134217728.0f))
		return 0;
	/* the float's three low mantissa bits cleared, as eight steps hold */
	stepf = (float)(int32_t)dt;
	memcpy(&bits, &stepf, sizeof(bits));
	bits &= ~7u;
	memcpy(&stepf, &bits, sizeof(bits));
	step = (int32_t)stepf;
	for (k = 0; k < 8; k++)
	{
		const int32_t u = (int32_t)((uint32_t)base + (uint32_t)step * k);
		sign |= u;
		texels[k] = (uint32_t)u >> 16;
	}
	return sign >= 0;
}

/* Whether a texel coordinate reads itself under a wrap mode, for a texture
 * of 1 << size_log2 texels. */
static int pgs_texel_unwrapped(uint32_t t, uint32_t mode, uint32_t size_log2, uint32_t lo, uint32_t hi)
{
	if (size_log2 > 10)
		return 0;
	if (mode == CLAMPBits::REGION_CLAMP)
		return t >= lo && t <= hi;
	if (mode == CLAMPBits::REGION_REPEAT)
		return ((t & lo) | hi) == t && t < (1u << size_log2);
	return t < (1u << size_log2);
}

void GSInterface::rewrite_forwarded_clut_upload(
		const ContextState &ctx, PaletteUploadDescriptor &upload,
		uint32_t &palette_width, uint32_t &palette_height)
{
	// A palette drawn into the frame as two lines of eight pixels, DECAL
	// from a 32-bit texture, and loaded as the CLUT straight after is read
	// from the lines' texture instead: each entry from the texel the line
	// put there. Without this, every such palette ends the render pass.

	RenderPassState::Instance &fb_instance = render_pass.instances[render_pass.current_instance];
	const TEX0Bits &desc = ctx.tex0.desc;


	if (uint32_t(ctx.tex0.desc.CBP) != fb_instance.frame.desc.page(vram_size) * PGS_BLOCKS_PER_PAGE ||
	    fb_instance.frame.desc.PSM != PSMCT32 ||
	    ctx.tex0.desc.CSM != TEX0Bits::CSM_LAYOUT_RECT ||
	    fb_instance.color_write_mask != 0xffffff || render_pass.primitive_count < 2 ||
	    desc.CPSM != PSMCT32 || desc.PSM != PSMT4)
		return;

	uint32_t a_index = render_pass.primitive_count - 2;
	PrimitiveAttribute &prim_a = render_pass.prim[a_index];
	PrimitiveAttribute &prim_b = render_pass.prim[a_index + 1];

	if (prim_a.state != prim_b.state || prim_a.tex != prim_b.tex)
		return;

	if ((prim_a.state & (1u << STATE_BIT_LINE)) == 0)
		return;

	if ((prim_a.state & ((1u << STATE_BIT_PERSPECTIVE) | (1u << STATE_BIT_Z_TEST) | (1u << STATE_BIT_Z_WRITE))) != 0)
		return;

	// The lines draw into the current frame.
	if ((prim_a.state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) != render_pass.current_instance)
		return;

	// Point sampled, at level 0.
	if ((prim_a.tex & (TEX_SAMPLER_MAG_LINEAR_BIT | TEX_SAMPLER_MIN_LINEAR_BIT | TEX_SAMPLER_MIPMAP_LINEAR_BIT |
	                   (((1u << TEX_MAX_MIP_LEVEL_BITS) - 1u) << TEX_MAX_MIP_LEVEL_OFFSET))) != 0)
		return;
	{
		const TEX1Bits *tex1 = &registers.ctx[registers.prim.desc.CTXT].tex1.desc;
		if (tex1->MMAG != TEX1Bits::NEAREST || tex1->MMIN == TEX1Bits::LINEAR ||
		    tex1->MMIN == TEX1Bits::LINEAR_MIPMAP_NEAREST || tex1->MMIN == TEX1Bits::LINEAR_MIPMAP_LINEAR)
			return;
	}

	uint32_t a_state_index = prim_a.state & ((1u << STATE_INDEX_BIT_COUNT) - 1u);
	StateVector &state = render_pass.state_vectors[a_state_index];
	if ((state.combiner & (COMBINER_TME_BIT | COMBINER_FOG_BIT)) != COMBINER_TME_BIT)
		return;

	if (((state.combiner >> COMBINER_MODE_OFFSET) & ((1u << COMBINER_MODE_BITS) - 1u)) != COMBINER_DECAL)
		return;

	if ((state.blend_mode & (BLEND_MODE_ABE_BIT | BLEND_MODE_DATE_BIT | BLEND_MODE_DATM_BIT)) != 0)
		return;

	// Every pixel's RGB is written: the test passes, or it fails onto
	// RGB, with alpha masked either way.
	if ((state.blend_mode & BLEND_MODE_ATE_BIT) != 0)
	{
		uint32_t atst = (state.blend_mode >> BLEND_MODE_ATE_MODE_OFFSET) & ((1u << BLEND_MODE_ATE_MODE_BITS) - 1u);
		uint32_t afail = (state.blend_mode >> BLEND_MODE_AFAIL_MODE_OFFSET) & ((1u << BLEND_MODE_AFAIL_MODE_BITS) - 1u);
		if (atst != ATST_ALWAYS && !(atst == ATST_NEVER && (afail == AFAIL_FB_ONLY || afail == AFAIL_RGB_ONLY)))
			return;
	}

	VertexPosition &pos0 = render_pass.positions[3 * a_index + 1];
	VertexPosition &pos1 = render_pass.positions[3 * a_index];
	VertexPosition &pos2 = render_pass.positions[3 * a_index + 4];
	VertexPosition &pos3 = render_pass.positions[3 * a_index + 3];

	// Rows 0 and 1, each from x = 0 to past the seventh pixel.
	if (pos0.pos.x != 0 || pos0.pos.y != 0 || pos1.pos.x <= 7 * PGS_SUBPIXELS || pos1.pos.y != 0 ||
	    pos2.pos.x != 0 || pos2.pos.y != PGS_SUBPIXELS || pos3.pos.x <= 7 * PGS_SUBPIXELS || pos3.pos.y != PGS_SUBPIXELS)
		return;

	// They write pixels 0 to 7 of both rows and nothing else, so the next
	// palette drawn there replaces all of this one.
	if (render_pass.scissor_lo.x > 0 || render_pass.scissor_lo.y > 0 || render_pass.scissor_hi.y < 1 ||
	    render_pass.scissor_hi.x < 7)
		return;
	if (render_pass.scissor_hi.x > 7 &&
	    (((pos1.pos.x + PGS_SUBPIXELS - 1) >> PGS_SUBPIXEL_BITS) != 8 ||
	     ((pos3.pos.x + PGS_SUBPIXELS - 1) >> PGS_SUBPIXEL_BITS) != 8))
		return;

	VertexAttribute &attr0 = render_pass.attributes[3 * a_index + 1];
	VertexAttribute &attr1 = render_pass.attributes[3 * a_index];
	VertexAttribute &attr2 = render_pass.attributes[3 * a_index + 4];
	VertexAttribute &attr3 = render_pass.attributes[3 * a_index + 3];

	// All entries come from one row of the source.
	if (attr0.uv.y != attr1.uv.y || attr0.uv.y != attr2.uv.y || attr0.uv.y != attr3.uv.y)
		return;

	uint32_t tex_index = prim_a.tex & ((1u << TEX_TEXTURE_INDEX_BITS) - 1u);
	if (tex_index >= render_pass.tex_sources.size())
		return;
	const TextureSource *source = &render_pass.tex_sources[tex_index];
	if (source->tex0.PSM != PSMCT32)
		return;

	uint32_t texels[16];
	if (!pgs_line_texels(pos1.pos.x, attr0.uv.x, attr1.uv.x, texels) ||
	    !pgs_line_texels(pos3.pos.x, attr2.uv.x, attr3.uv.x, texels + 8))
		return;

	// The row, stepped the same way: a constant V truncated from its float.
	PGS_STEP_FLOAT v_float = (float)(int32_t)((uint32_t)attr0.uv.y << 12);
	uint32_t row = (uint32_t)(int32_t)v_float >> 16;
	if (!pgs_texel_unwrapped(row, source->clamp.WMT, source->tex0.TH, source->clamp.MINV, source->clamp.MAXV))
		return;

	uint32_t lo = texels[0], hi = texels[0];
	uint32_t i;
	for (i = 0; i < 16; i++)
	{
		if (!pgs_texel_unwrapped(texels[i], source->clamp.WMS, source->tex0.TW, source->clamp.MINU, source->clamp.MAXU))
			return;
		lo = texels[i] < lo ? texels[i] : lo;
		hi = texels[i] > hi ? texels[i] : hi;
	}
	if (hi - lo > 255)
		return;

	upload.tex0.desc.CSM = TEX0Bits::CSM_LAYOUT_LINE;
	upload.tex0.desc.CBP = source->tex0.TBP0;
	upload.texclut.desc.CBW = source->tex0.TBW;
	upload.texclut.desc.COU = 0;
	upload.texclut.desc.COV = row;
	upload.csm2_x_bias = lo;
	for (i = 0; i < 4; i++)
		upload.csm2_x_offsets[i] = (texels[4 * i] - lo) | ((texels[4 * i + 1] - lo) << 8) |
		                           ((texels[4 * i + 2] - lo) << 16) | ((texels[4 * i + 3] - lo) << 24);
	// Alpha is masked, so it stays the page's own.
	upload.csm1_reference_base = fb_instance.frame.desc.page(vram_size) * PGS_BLOCKS_PER_PAGE;
	upload.csm1_mask = 0xff000000u;

	palette_width = hi - lo + 1;
	palette_height = 1;

	// These lines replace every pixel the previous forwarded pair wrote,
	// so that pair need not be drawn, unless something of the same frame
	// was drawn in between. Only the last pair reaches memory.
	uint32_t prev = render_pass.forwarded_palette_lines;
	if (prev != UINT32_MAX && a_index - prev <= 256 &&
	    (render_pass.prim[prev].state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) == render_pass.current_instance)
	{
		for (i = prev + 2; i < a_index; i++)
			if ((render_pass.prim[i].state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) == render_pass.current_instance)
				break;
		if (i == a_index)
		{
			render_pass.prim[prev].bb = i16vec4{ 0, 0, -1, -1 };
			render_pass.prim[prev + 1].bb = i16vec4{ 0, 0, -1, -1 };
		}
	}
	render_pass.forwarded_palette_lines = a_index;
}
void GSInterface::handle_clut_upload(uint32_t ctx_index)
{
	ContextState &ctx = registers.ctx[ctx_index];
	TEX0Bits &desc = ctx.tex0.desc;

	bool load_clut = false;

	uint32_t psm = uint32_t(desc.PSM);
	uint32_t cpsm = uint32_t(desc.CPSM);
	uint32_t csa = uint32_t(desc.CSA);

	// Fixup buggy case with PSMCT24, which is not supported.
	if (cpsm == PSMCT24)
		cpsm = PSMCT32;

	// Only upload if PSM is valid.
	if (!is_palette_format(psm))
		return;

	uint32_t CLD = uint32_t(desc.CLD);

	switch (CLD)
	{
	case TEX0Bits::CLD_LOAD:
		load_clut = true;
		break;
	case TEX0Bits::CLD_LOAD_WRITE_CBP0:
	case TEX0Bits::CLD_LOAD_WRITE_CBP1:
		load_clut = true;
		registers.cached_cbp[CLD & 1] = uint32_t(desc.CBP);
		break;
	case TEX0Bits::CLD_COMPARE_LOAD_CBP0:
	case TEX0Bits::CLD_COMPARE_LOAD_CBP1:
		load_clut = registers.cached_cbp[CLD & 1] != uint32_t(desc.CBP);
		registers.cached_cbp[CLD & 1] = uint32_t(desc.CBP);
		break;
	default:
		break;
	}

	if (!load_clut)
		return;

	// If there's a partial transfer in-flight, flush it.
	// The write should technically happen as soon as we write HWREG.
	// It's possible CLUT upload will depend on this.
	// TODO: Could hazard check this, but ... w/e. Hazards between copy and cache isn't that bad.
	if (transfer_state.host_to_local_active &&
	    transfer_payload_qwords() > transfer_state.last_flushed_qwords)
	{
		flush_pending_transfer(true);
	}

	PageRectCLUT page = {};
	uint32_t palette_width, palette_height;

	// Only target lower bank.
	if (cpsm == PSMCT32)
		csa &= 15;

	if (psm == PSMT8 || psm == PSMT8H)
	{
		if (desc.CSM != TEX0Bits::CSM_LAYOUT_RECT)
		{
			palette_width = 256;
			palette_height = 1;
		}
		else
		{
			palette_width = 16;
			palette_height = 16;
		}

		page.csa_mask = 0xffffu << csa;
	}
	else
	{
		if (desc.CSM != TEX0Bits::CSM_LAYOUT_RECT)
		{
			palette_width = 16;
			palette_height = 1;
		}
		else
		{
			palette_width = 8;
			palette_height = 4;
		}

		page.csa_mask = 1u << csa;
	}

	// For 32-bit color, read upper CLUT bank as well.
	if (cpsm == PSMCT32)
		page.csa_mask |= page.csa_mask << 16;

	// Queue up palette upload.
	PaletteUploadDescriptor palette_desc = {};
	palette_desc.texclut = registers.texclut;
	palette_desc.tex0.desc = desc;
	palette_desc.tex0.desc.CPSM = cpsm;

	// Normalize fields we don't care about.
	palette_desc.tex0.desc.TBP0 = 0;
	palette_desc.tex0.desc.TFX = 0;
	palette_desc.tex0.desc.TW = 0;
	palette_desc.tex0.desc.TH = 0;
	palette_desc.tex0.desc.TCC = 0;
	palette_desc.tex0.desc.TBW = 0;
	palette_desc.tex0.desc.CLD = 0;
	palette_desc.tex0.desc.CSA = csa;

	rewrite_forwarded_clut_upload(ctx, palette_desc, palette_width, palette_height);

	bool csm2 = palette_desc.tex0.desc.CSM == TEX0Bits::CSM_LAYOUT_LINE;
	uint32_t x_offset = csm2 ? palette_desc.texclut.desc.COU * TEX0Bits::COU_SCALE : 0;
	uint32_t y_offset = csm2 ? palette_desc.texclut.desc.COV : 0;
	x_offset += palette_desc.csm2_x_bias;

	PageRect clut_page = compute_page_rect(uint32_t(palette_desc.tex0.desc.CBP), x_offset, y_offset,
	                                   palette_width, palette_height,
	                                   palette_desc.texclut.desc.CBW,
	                                   cpsm);

	page.base_page = clut_page.base_page;
	page.page_width = clut_page.page_width;
	page.page_height = clut_page.page_height;
	page.page_stride = clut_page.page_stride;
	page.block_mask = clut_page.block_mask;
	page.write_mask = clut_page.write_mask;

	tracker.mark_texture_read(page);
	tracker.register_cached_clut_clobber(page);

	// Try to find a memoized palette. In case game constantly uploads CLUT redundantly.
	// This is very common, and this optimization is extremely important.
	uint32_t punchthrough_candidate = UINT32_MAX;
	palette_desc.incoming_clut_instance = render_pass.clut_instance;

	for (uint32_t i = render_pass.num_memoized_palettes; i; i--)
	{
		RenderPassState::MemoizedPaletteState &memoized = render_pass.memoized_palettes[i - 1];

		// Try to optimize for a certain pattern where a game is doing
		// 256 color, 16 color, 256 color, 16 color, etc.

		// If a later update wrote something that this update did not write, we have diverging history.
		// Normally, games don't seem to use CSA offsets much, so this should be okay?
		if ((memoized.csa_mask & ~page.csa_mask) != 0)
		{
			// More than one candidate, ignore.
			// Also, if the 256 color entry doesn't clobber the full CSA bank, we cannot know for sure there
			// aren't any secondary CLUT updates that need to be preserved somehow.
			if (punchthrough_candidate != UINT32_MAX || memoized.csa_mask != UINT32_MAX)
				break;

			punchthrough_candidate = memoized.clut_instance;
			continue;
		}

		if (memoized.csa_mask == page.csa_mask &&
		    memoized.upload.texclut.bits == palette_desc.texclut.bits &&
		    memoized.upload.tex0.bits == palette_desc.tex0.bits &&
		    memoized.upload.csm2_x_bias == palette_desc.csm2_x_bias &&
		    memoized.upload.csm2_x_offsets[0] == palette_desc.csm2_x_offsets[0] &&
		    memoized.upload.csm2_x_offsets[1] == palette_desc.csm2_x_offsets[1] &&
		    memoized.upload.csm2_x_offsets[2] == palette_desc.csm2_x_offsets[2] &&
		    memoized.upload.csm2_x_offsets[3] == palette_desc.csm2_x_offsets[3] &&
		    memoized.upload.csm1_mask == palette_desc.csm1_mask &&
		    memoized.upload.csm1_reference_base == palette_desc.csm1_reference_base)
		{
			// We found the candidate, but we must be appending our 16 color write on top of the same CLUT
			// state we used to have at the time of CLUT commit.
			if (punchthrough_candidate != UINT32_MAX && punchthrough_candidate != memoized.upload.incoming_clut_instance)
				break;

			if (memoized.clut_instance != render_pass.clut_instance)
				mark_texture_state_dirty();
			render_pass.clut_instance = memoized.clut_instance;

			// Move to end.
			if (i < render_pass.num_memoized_palettes)
			{
				memmove(render_pass.memoized_palettes + i - 1,
				        render_pass.memoized_palettes + i,
				        (render_pass.num_memoized_palettes - i) * sizeof(render_pass.memoized_palettes[0]));

				RenderPassState::MemoizedPaletteState &last_memoized = render_pass.memoized_palettes[render_pass.num_memoized_palettes - 1];
				last_memoized.csa_mask = page.csa_mask;
				last_memoized.upload = palette_desc;
				last_memoized.clut_instance = render_pass.clut_instance;
			}

			return;
		}
	}

	render_pass.clut_instance = renderer.update_palette_cache(palette_desc);
	bool replacing_clut = render_pass.latest_clut_instance == render_pass.clut_instance;
	render_pass.latest_clut_instance = render_pass.clut_instance;
	mark_texture_state_dirty();

	if (replacing_clut)
	{
		// If we replaced an existing memoization entry which went unused, it's no longer part of the cache.
		for (uint32_t i = 0; i < render_pass.num_memoized_palettes; i++)
		{
			if (render_pass.memoized_palettes[i].clut_instance == render_pass.clut_instance)
			{
				render_pass.num_memoized_palettes--;

				// Avoid case where incoming CLUT == new CLUT instance, which can happen if we have a replacing update.
				// The memoization cache will know about the true incoming CLUT instance.
				palette_desc.incoming_clut_instance = render_pass.memoized_palettes[i].upload.incoming_clut_instance;

				if (i < render_pass.num_memoized_palettes)
				{
					memmove(render_pass.memoized_palettes + i,
					        render_pass.memoized_palettes + i + 1,
					        (render_pass.num_memoized_palettes - i) * sizeof(render_pass.memoized_palettes[0]));
				}

				break;
			}
		}
	}

	// Maintain a sliding window.
	if (render_pass.num_memoized_palettes == NumMemoizedPalettes)
	{
		memmove(render_pass.memoized_palettes, render_pass.memoized_palettes + 1,
		        sizeof(render_pass.memoized_palettes) - sizeof(render_pass.memoized_palettes[0]));
		render_pass.num_memoized_palettes--;
	}

	RenderPassState::MemoizedPaletteState &memoized = render_pass.memoized_palettes[render_pass.num_memoized_palettes++];
	memoized.clut_instance = render_pass.clut_instance;
	memoized.csa_mask = page.csa_mask;
	memoized.upload = palette_desc;


	if (!replacing_clut)
	{
		render_pass.pending_palette_updates++;
		if (render_pass.pending_palette_updates >= CLUTInstances)
			tracker.flush_render_pass(FlushReason::Overflow);
	}
}

void GSInterface::handle_tex0_write(uint32_t ctx_index)
{
	handle_clut_upload(ctx_index);
	tracker.flush_if_memory_pressure();
}

void GSInterface::handle_miptbl_gen(uint32_t ctx_index)
{
	ContextState &ctx = registers.ctx[ctx_index];
	TEX0Bits &tex0 = ctx.tex0.desc;
	TEX1Bits &tex1 = ctx.tex1.desc;

	if (!tex1.MTBA)
		return;

	// Auto-generate MIPTBL1 when TEX0 is written, and MTBA is set.

	uint32_t base = tex0.TBP0;
	uint32_t TW = tex0.TW;
	uint32_t TH = tex0.TH;
	uint32_t W = 1u << TW;
	uint32_t H = 1u << TH;
	uint32_t row_length_64 = W / 64;

	LocalDataStructure layout = get_data_structure(uint32_t(tex0.PSM));
	uint32_t num_blocks = (W >> layout.block_width_log2) * (H >> layout.block_height_log2);
	base += num_blocks;

	num_blocks /= 4;
	row_length_64 /= 2;
	ctx.miptbl_1_3.desc.TBP1 = base;
	ctx.miptbl_1_3.desc.TBW1 = row_length_64;
	base += num_blocks;

	num_blocks /= 4;
	row_length_64 /= 2;
	ctx.miptbl_1_3.desc.TBP2 = base;
	ctx.miptbl_1_3.desc.TBW2 = row_length_64;
	base += num_blocks;

	ctx.miptbl_1_3.desc.TBP3 = base;
	ctx.miptbl_1_3.desc.TBW3 = row_length_64;

	state_tracker.dirty_flags |= STATE_DIRTY_TEX_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT;
}

void GSInterface::shift_vertex_queue()
{
	if (vertex_queue.count == 3)
	{
		vertex_queue.head = vertex_queue.slot(1);
		vertex_queue.count = 2;
	}
}

/* The kernels address the two structs by byte offset, so the shared layout
 * they assume is pinned here. */
static_assert(sizeof(VertexAttribute) == PGS_ATTR_SIZE, "VertexAttribute size moved");
static_assert(offsetof(VertexAttribute, st) == PGS_ATTR_ST_OFFSET, "attr.st moved");
static_assert(offsetof(VertexAttribute, q) == PGS_ATTR_Q_OFFSET, "attr.q moved");
static_assert(offsetof(VertexAttribute, fog) == PGS_ATTR_FOG_OFFSET, "attr.fog moved");
static_assert(offsetof(VertexPosition, z) == 8, "pos.z moved");
static_assert(sizeof(VertexPosition) == 16, "VertexPosition size moved");

void GSInterface::gather_kick_regs(pgs_kick_regs &g) const
{
	g.st = registers.st.bits;
	g.rgbaq = registers.rgbaq.bits;
	g.uv = registers.uv.words[0];
	g.fog = registers.fog.words[1] >> 24;
	g.ofx = render_pass.ofx;
	g.ofy = render_pass.ofy;
}

void GSInterface::vertex_kick_xyz(Reg64<XYZBits> xyz)
{
	pgs_kick_regs g;

	shift_vertex_queue();
	gather_kick_regs(g);

	pgs_build_position_padded(&g, xyz.words[0], xyz.words[1],
	                          &vertex_queue.pos[vertex_queue.slot(vertex_queue.count)]);
	pgs_build_attribute(&g, float(g.fog),
	                    &vertex_queue.attr[vertex_queue.slot(vertex_queue.count)]);

	vertex_queue.count++;
}

void GSInterface::vertex_kick_xyzf(Reg64<XYZFBits> xyzf, uint32_t packed_z, bool packed_ftoi4)
{
	pgs_kick_regs g;

	shift_vertex_queue();
	gather_kick_regs(g);

	/* XYZF2 carries Z in 24 bits and fog in the top byte of the same word. */
	pgs_build_position_padded(&g, xyzf.words[0], xyzf.words[1] & 0xffffffu,
	                          &vertex_queue.pos[vertex_queue.slot(vertex_queue.count)]);
	pgs_build_attribute(&g, float(xyzf.words[1] >> 24),
	                    &vertex_queue.attr[vertex_queue.slot(vertex_queue.count)]);
	if (field_display_mode == 2 && packed_ftoi4)
	{
		uint32_t tag = (packed_z & 0x0fffffffu) | 0x80000000u;
		memcpy(reinterpret_cast<uint8_t *>(&vertex_queue.pos[vertex_queue.slot(vertex_queue.count)]) + 12, &tag, 4);
	}

	vertex_queue.count++;
}

void GSInterface::finish_field_vertex(VertexPosition &pos, VertexAttribute &attr)
{
	const ContextState &native = registers.ctx[registers.prim.desc.CTXT];
	uint32_t tag;
	unsigned channel_tile = rr5_render_channel_tile(native.tex0.bits, native.clamp.bits, native.alpha.bits, native.frame.bits);
	memcpy(&tag, reinterpret_cast<const uint8_t *>(&pos) + 12, 4);
	if ((rr5_render_main(native.frame.bits) || rr5_render_depth_target(native.frame.bits)) &&
		!(field_full_overlay && channel_tile))
	{
		pos.pos.x = rr5_render_scale(pos.pos.x, field_display_width, 640);
		pos.pos.y = rr5_render_scale(pos.pos.y, 480, 224);
	}
	if (field_display_mode == 2 && (rr5_render_main(native.frame.bits) ||
		rr5_render_depth_target(native.frame.bits)))
	{
		pos.z = rr5_render_depth((tag & 0x80000000u) ? tag : pos.z, (tag & 0x80000000u) != 0);
		if (rr5_render_depth_target(native.frame.bits))
			attr.rgba = rr5_render_depth(attr.rgba, 0);
	}
	rr5_render_attribute(&attr.st.x, &attr.st.y, &attr.uv.x, &attr.uv.y,
		native.tex0.bits, field_display_width);
	if (channel_tile)
	{
		attr.st.x *= 16.0f;
		attr.st.y *= 8.0f;
	}
}
bool GSInterface::get_and_clear_dirty_flag(StateDirtyFlags flags)
{
	bool ret = (state_tracker.dirty_flags & flags) != 0;
	if (ret)
		state_tracker.dirty_flags &= ~flags;
	return ret;
}

void GSInterface::mark_render_pass_has_texture_feedback(const TEX0Bits &tex0, RenderPass::Feedback mode)
{
	if (render_pass.feedback_mode != RenderPass::Feedback::None && mode != render_pass.feedback_mode)
		tracker.flush_render_pass(FlushReason::TextureHazard);

	if (render_pass.feedback_mode != RenderPass::Feedback::None)
	{
		if (uint32_t(tex0.PSM) != render_pass.feedback_psm ||
		    (is_palette_format(render_pass.feedback_psm) &&
		     render_pass.feedback_cpsm != uint32_t(tex0.CPSM)))
		{
			tracker.flush_render_pass(FlushReason::TextureHazard);
		}
	}

	if (render_pass.feedback_mode == RenderPass::Feedback::None)
	{
		render_pass.feedback_mode = mode;
		render_pass.feedback_psm = uint32_t(tex0.PSM);
		render_pass.feedback_cpsm = is_palette_format(render_pass.feedback_psm) ? uint32_t(tex0.CPSM) : 0;
	}

	if (render_pass.feedback_mode == RenderPass::Feedback::Depth)
		render_pass.instances[render_pass.current_instance].z_feedback = true;
}

void GSInterface::check_frame_buffer_state()
{
	Reg64<PRIMBits> &prim = registers.prim;
	ContextState &ctx = rendering_context(prim.desc.CTXT);

	if (!get_and_clear_dirty_flag(STATE_DIRTY_FB_BIT))
	{
		assert(render_pass.instances[render_pass.current_instance].frame.desc.compat_for_memory(ctx.frame.desc, vram_size));
		assert(render_pass.instances[render_pass.current_instance].zbuf.desc.compat_for_memory(ctx.zbuf.desc, vram_size));
		return;
	}

	RenderPassState::Instance *inst = &render_pass.instances[render_pass.current_instance];
	bool fb_delta = !inst->frame.desc.compat_for_memory(ctx.frame.desc, vram_size);
	bool z_delta = !inst->zbuf.desc.compat_for_memory(ctx.zbuf.desc, vram_size);

	if (render_pass.primitive_count && (fb_delta || (z_delta && inst->z_sensitive)))
	{
		render_pass.current_instance = render_pass.num_instances;

		bool can_fuse_render_pass = !render_pass.has_hazardous_short_term_texture_caching;

		// If we have short-term cached textures, any framebuffer change will need to invalidate those textures,
		// and therefore end the render pass.
		// Short-term textures are effectively defer-invalidated until next framebuffer change.
		if (can_fuse_render_pass)
		{
			for (uint32_t instance = 0; instance < render_pass.num_instances; instance++)
			{
				RenderPassState::Instance &test_inst = render_pass.instances[instance];
				if (test_inst.frame.desc.compat_for_memory(ctx.frame.desc, vram_size) &&
				    (!test_inst.z_sensitive || test_inst.zbuf.desc.compat_for_memory(ctx.zbuf.desc, vram_size)))
				{
					render_pass.current_instance = instance;
					break;
				}
			}
		}

		if (render_pass.current_instance == render_pass.num_instances)
		{
			// Allocate new offset instance if we can, otherwise, we're forced to flush early.
			if (render_pass.num_instances < MaxRenderPassInstances && can_fuse_render_pass)
			{
				render_pass.instances[render_pass.current_instance] = {};
				render_pass.num_instances++;
				tracker.invalidate_texture_cache(render_pass.clut_instance);
				if (render_pass.has_optimized_short_term_texture_caching)
					tracker.invalidate_fb_write_short_term_references();
			}
			else
			{
				// The pass starts over from its last instance; the frame
				// and Z set below replace what that held.
				render_pass.current_instance = render_pass.num_instances - 1;
				flush_pending_transfer(true);
				tracker.flush_render_pass(FlushReason::FBPointer);
			}
		}

		// Force data structures to be updated in the new context.
		fb_delta = true;
		z_delta = true;
		render_pass.last_triangle_is_parallelogram_candidate = false;
		inst = &render_pass.instances[render_pass.current_instance];
	}

	if (fb_delta)
	{
		LocalDataStructure fb_layout = get_data_structure(ctx.frame.desc.PSM);
		inst->fb_page_width_log2 = fb_layout.page_width_log2;
		inst->fb_page_height_log2 = fb_layout.page_height_log2;
		inst->frame = ctx.frame;
		state_tracker.dirty_flags |= STATE_DIRTY_POTENTIAL_FEEDBACK_REGION_BIT;
	}

	if (z_delta)
	{
		LocalDataStructure z_layout = get_data_structure(ctx.zbuf.desc.PSM);
		inst->z_page_width_log2 = z_layout.page_width_log2;
		inst->z_page_height_log2 = z_layout.page_height_log2;
		inst->zbuf = ctx.zbuf;
		state_tracker.dirty_flags |= STATE_DIRTY_POTENTIAL_FEEDBACK_REGION_BIT;
	}

	// This is treated as an implicit texflush. Just makes sure we recheck the texture when changing FB.
	if (fb_delta || z_delta)
		state_tracker.texflush_counter++;

	assert(inst->frame.desc.compat_for_memory(ctx.frame.desc, vram_size));
	assert(inst->zbuf.desc.compat_for_memory(ctx.zbuf.desc, vram_size));
}

uint32_t GSInterface::find_or_place_unique_state_vector(const StateVector &state)
{
	uint32_t state_index;

	StateVector &last_state = state_tracker.last_state_vector;
	if (!render_pass.state_vectors.empty() &&
	    state.blend_mode == last_state.blend_mode &&
	    state.combiner == last_state.combiner &&
	    state.dimx.x == last_state.dimx.x &&
	    state.dimx.y == last_state.dimx.y)
	{
		return state_tracker.last_state_index;
	}

	Util::Hasher hasher;

	hasher.u32(state.blend_mode);
	hasher.u32(state.combiner);
	hasher.u32(state.dimx.x);
	hasher.u32(state.dimx.y);

	Util::IntrusivePODWrapper<unsigned int> *cached_state_index = render_pass.state_vector_map.find(hasher.get());
	if (cached_state_index)
	{
		state_index = cached_state_index->get();
	}
	else
	{
		state_index = uint32_t(render_pass.state_vectors.size());
		render_pass.state_vectors.push_back(state);
		render_pass.state_vector_map.emplace_replace(hasher.get(), state_index);
	}

	last_state = state;
	state_tracker.last_state_index = state_index;

	return state_index;
}

uint32_t GSInterface::drawing_kick_update_state_vector()
{
	if (!get_and_clear_dirty_flag(STATE_DIRTY_STATE_BIT))
		return state_tracker.last_state_index;

	Reg64<PRIMBits> &prim = registers.prim;
	ContextState &ctx = rendering_context(prim.desc.CTXT);

	StateVector state = {};

	// Dither enable
	if (registers.dthe.desc.DTHE)
	{
		state.blend_mode |= BLEND_MODE_DTHE_BIT;
		state.dimx.x = registers.dimx.words[0];
		state.dimx.y = registers.dimx.words[1];
	}

	if (ctx.test.desc.ATE && ctx.test.desc.ATST != ATST_ALWAYS) // ALWAYS pass is meaningless.
	{
		// This degenerates into Z write disable, and color passes as normal.
		// No need to ever do the test.
		bool implied_z_mask = ctx.test.desc.ATST == ATST_NEVER &&
		                      ctx.test.desc.AFAIL == AFAIL_FB_ONLY;

		if (!implied_z_mask)
		{
			state.blend_mode |= BLEND_MODE_ATE_BIT;
			state.blend_mode |= ctx.test.desc.ATST << BLEND_MODE_ATE_MODE_OFFSET;
			state.blend_mode |= ctx.test.desc.AFAIL << BLEND_MODE_AFAIL_MODE_OFFSET;
		}
	}

	state.blend_mode |= ctx.test.desc.DATE ? BLEND_MODE_DATE_BIT : 0;
	state.blend_mode |= ctx.test.desc.DATM ? BLEND_MODE_DATM_BIT : 0;

	// Enabling AA1 seems to imply alpha blending?
	if (prim.desc.ABE || prim.desc.AA1)
	{
		state.blend_mode |= ctx.alpha.desc.A << BLEND_MODE_A_MODE_OFFSET;
		state.blend_mode |= ctx.alpha.desc.B << BLEND_MODE_B_MODE_OFFSET;
		state.blend_mode |= ctx.alpha.desc.C << BLEND_MODE_C_MODE_OFFSET;
		state.blend_mode |= ctx.alpha.desc.D << BLEND_MODE_D_MODE_OFFSET;
	}

	if (prim.desc.ABE)
	{
		state.blend_mode |= BLEND_MODE_ABE_BIT;
		state.blend_mode |= registers.pabe.desc.PABE ? BLEND_MODE_PABE_BIT : 0;
	}

	state.blend_mode |= registers.colclamp.desc.CLAMP ? BLEND_MODE_COLCLAMP_BIT : 0;
	state.blend_mode |= ctx.fba.desc.FBA ? BLEND_MODE_FB_ALPHA_BIT : 0;

	if (prim.desc.TME)
	{
		state.combiner |= COMBINER_TME_BIT;
		state.combiner |= ctx.tex0.desc.TCC ? COMBINER_TCC_BIT : 0;
		state.combiner |= uint32_t(ctx.tex0.desc.TFX) << COMBINER_MODE_OFFSET;
	}

	state.combiner |= prim.desc.FGE ? COMBINER_FOG_BIT : 0;
	return find_or_place_unique_state_vector(state);
}

void GSInterface::update_texture_page_rects()
{
	Reg64<PRIMBits> &prim = registers.prim;
	ContextState &ctx = rendering_context(prim.desc.CTXT);
	uint32_t psm = uint32_t(ctx.tex0.desc.PSM);
	StateTracker::StateTrackerTexture &tex = state_tracker.tex;

	// Mark that we're starting a read. This will check for any hazards and flush render pass if need be.
	for (uint32_t level = 0; level < tex.rect.levels; level++)
	{
		tex.page_rects[level] = compute_page_rect(
				tex.levels[level].base,
				tex.rect.x >> level,
				tex.rect.y >> level,
				tex.rect.width >> level,
				tex.rect.height >> level,
				tex.levels[level].stride,
				psm);
	}
}

void GSInterface::texture_page_rects_read_safe_region()
{
	PageRect rect = {};
	rect.base_page = render_pass.potential_feedback.base_page;
	rect.page_width = render_pass.potential_feedback.max_safe_page + 1;
	rect.page_height = 1;
	rect.page_stride = 0;
	rect.block_mask = UINT32_MAX;
	rect.write_mask = UINT32_MAX;

	tracker.mark_texture_read(rect);
}

void GSInterface::texture_page_rects_read_region(const ivec4 &uv_bb)
{
	Reg64<PRIMBits> &prim = registers.prim;
	ContextState &ctx = rendering_context(prim.desc.CTXT);

	assert(render_pass.is_potential_feedback);
	RenderPassState::PotentialFeedback &feedback = render_pass.potential_feedback;

	assert(state_tracker.tex.rect.levels == 1);
	uint32_t tex_base_page = uint32_t(rr5_render_texture_base(ctx.tex0.bits, field_display_width)) / PGS_BLOCKS_PER_PAGE;

	assert(uv_bb.z >= 0);
	assert(uv_bb.w >= 0);
	uint32_t max_page_x = uint32_t(uv_bb.z) >> feedback.page_width_log2;
	uint32_t max_page_y = uint32_t(uv_bb.w) >> feedback.page_height_log2;

	if (!get_and_clear_dirty_flag(STATE_DIRTY_POTENTIAL_FEEDBACK_REGION_BIT))
	{
		// Don't have to loop over all pages if we know we won't collide.
		// It's only safe to skip the page traversal if we have checked once already
		// and frame buffer pointer isn't stale.
		if (max_page_x + max_page_y * feedback.page_stride <= feedback.max_safe_page)
			return;
	}

	// Clamp the hazard region so we don't falsely invalidate the texture.
	PageRect rect = {};
	rect.base_page = tex_base_page;
	rect.page_width = max_page_x + 1 + feedback.width_bias;
	rect.page_height = max_page_y + 1;
	rect.page_stride = feedback.page_stride;
	rect.block_mask = UINT32_MAX;
	rect.write_mask = UINT32_MAX;

	tracker.mark_texture_read(rect);
}

// The pages a draw samples, uv_bb, against the frame buffer writes of this
// render pass: the pass ends only if one of them was written in it.
void GSInterface::texture_page_rects_read_uv(const ivec4 &uv_bb)
{
	Reg64<PRIMBits> &prim = registers.prim;
	ContextState &ctx = rendering_context(prim.desc.CTXT);
	const uint32_t psm = uint32_t(ctx.tex0.desc.PSM);
	LocalDataStructure layout = get_data_structure(psm);

	uint32_t stride = uint32_t(ctx.tex0.desc.TBW);
	if (psm == PSMT4 || psm == PSMT8)
		stride >>= 1;
	if (stride == 0 || uv_bb.x < 0 || uv_bb.y < 0)
	{
		texture_page_rects_read_full();
		return;
	}

	uint32_t min_x = uint32_t(uv_bb.x) >> layout.page_width_log2;
	uint32_t min_y = uint32_t(uv_bb.y) >> layout.page_height_log2;
	uint32_t max_x = uint32_t(uv_bb.z) >> layout.page_width_log2;
	uint32_t max_y = uint32_t(uv_bb.w) >> layout.page_height_log2;

	PageRect rect = {};
	rect.base_page = uint32_t(rr5_render_texture_base(ctx.tex0.bits, field_display_width)) / PGS_BLOCKS_PER_PAGE + min_y * stride + min_x;
	// A base that is not page aligned straddles one more page.
	rect.page_width = max_x - min_x + 1 + ((rr5_render_texture_base(ctx.tex0.bits, field_display_width) & (PGS_BLOCKS_PER_PAGE - 1)) != 0 ? 1 : 0);
	rect.page_height = max_y - min_y + 1;
	rect.page_stride = stride;
	rect.block_mask = UINT32_MAX;
	rect.write_mask = UINT32_MAX;

	tracker.mark_texture_read(rect);
}

void GSInterface::texture_page_rects_read_full()
{
	StateTracker::StateTrackerTexture &tex = state_tracker.tex;
	for (uint32_t level = 0; level < tex.rect.levels; level++)
		tracker.mark_texture_read(state_tracker.tex.page_rects[level]);
}

void GSInterface::invalidate_texture_hash(Util::Hash hash, bool clut)
{
	if (!clut)
	{
		// Any CLUT texture will make palette bank part of the hash.
		RenderPassState::TextureStateToLocalIndex *tex = render_pass.texture_map.find(hash);
		if (tex)
			tex->valid = false;
	}

	mark_texture_state_dirty();
}

void GSInterface::forget_in_render_pass_memoization()
{
	// Forget any palette memoization.
	render_pass.num_memoized_palettes = 0;
	mark_texture_state_dirty();
}

/* Every texture of the pass not cached past it read again at its next
 * use (a page's list of them was full when one was written to). */
void GSInterface::forget_short_term_textures()
{
	for (RenderPassState::TextureStateToLocalIndex &tex : render_pass.texture_map)
		if (!tex.long_term)
			tex.valid = false;
	mark_texture_state_dirty();
}

void GSInterface::recycle_image_handle(Vulkan::ImageHandle image)
{
	renderer.recycle_image_handle(std::move(image));
}

uint64_t GSInterface::query_timeline()
{
	return renderer.query_timeline();
}

void GSInterface::mark_texture_state_dirty()
{
	state_tracker.last_texture_index = UINT32_MAX;
	state_tracker.last_texture_index_valid_at_texflush = 0;
	state_tracker.dirty_flags |= STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_TEX_BIT;
}

void GSInterface::mark_texture_state_dirty_with_flush()
{
	mark_texture_state_dirty();
	state_tracker.texflush_counter++;
}

uint32_t GSInterface::drawing_kick_update_texture(FBFeedbackMode feedback_mode, const ivec4 &uv_bb, const ivec4 &bb)
{
	if (field_display_width)
	{
		const ContextState &guest = registers.ctx[registers.prim.desc.CTXT];
		unsigned native_page;
		if (rr5_render_full_lookup(guest.tex0.bits, field_display_width))
			field_full_overlay = true;
		else if (rr5_render_colour_lookup(guest.tex0.bits, guest.clamp.bits, &native_page))
		{
			unsigned index = native_page ? 1 : 0;
			field_full_overlay = false;
			if (field_mirror_epoch[index] != field_colour_epoch[index])
			{
				if (field_display_width == 720 && native_page == 0 && !field_depth_spilled)
				{
					prepare_rr5_native_depth(1);
					tracker.flush_render_pass(FlushReason::TextureHazard);
					renderer.copy_rr5_wrapped_depth(1);
					field_depth_spilled = true;
				}
				PageRect source = {}, destination = {};
				source.base_page = rr5_render_colour_page(native_page, field_display_width);
				source.page_width = rr5_render_pages(field_display_width);
				source.page_height = 1;
				source.block_mask = source.write_mask = UINT32_MAX;
				destination.base_page = native_page;
				destination.page_width = 70;
				destination.page_height = 1;
				destination.block_mask = destination.write_mask = UINT32_MAX;
				(void)tracker.mark_transfer_copy(destination, source);
				tracker.invalidate_texture_cache(render_pass.clut_instance);
				renderer.materialize_rr5_native_view(source.base_page, native_page, field_display_width, 0);
				field_mirror_epoch[index] = field_colour_epoch[index];
			}
		}
	}

	if (!get_and_clear_dirty_flag(STATE_DIRTY_TEX_BIT))
	{
		assert(state_tracker.last_texture_index != UINT32_MAX);
		assert(state_tracker.last_texture_index_valid_at_texflush == state_tracker.texflush_counter);
		return state_tracker.last_texture_index;
	}

	Reg64<PRIMBits> &prim = registers.prim;
	ContextState &ctx = rendering_context(prim.desc.CTXT);

	if (feedback_mode == FBFeedbackMode::Pixel)
	{
		mark_render_pass_has_texture_feedback(ctx.tex0.desc,
		                                      render_pass.is_color_feedback ?
		                                      RenderPass::Feedback::Color : RenderPass::Feedback::Depth);

		// Lock the current CLUT upload as sensitive.
		if (is_palette_format(render_pass.feedback_psm))
			renderer.mark_clut_read(render_pass.clut_instance);

		// Special index indicating on-tile feedback.
		// We could add a different sentinel for depth feedback.
		// 1024k CLUT instances and 32 sub-banks. Fits in 15 bits. Use bit 15 MSB to mark feedback texture.
		return (1u << (TEX_TEXTURE_INDEX_BITS - 1u)) | (render_pass.clut_instance * 32 + uint32_t(ctx.tex0.desc.CSA));
	}

	TextureDescriptor desc = {};

	// Disregard texture state that does not affect upload.
	desc.tex0 = ctx.tex0;
	desc.tex1 = ctx.tex1;
	desc.clamp = ctx.clamp;
	desc.samples = 1;

	uint32_t psm = uint32_t(desc.tex0.desc.PSM);
	uint32_t cpsm = uint32_t(desc.tex0.desc.CPSM);

	// Fixup buggy case with PSMCT24, which is not supported.
	if (cpsm == PSMCT24)
	{
		cpsm = PSMCT32;
		desc.tex0.desc.CPSM = PSMCT32;
	}

	uint32_t csa_mask = 0;

	if (is_palette_format(psm))
	{
		desc.palette_bank = render_pass.clut_instance;
		desc.latest_palette_bank = render_pass.latest_clut_instance;

		// Only allowed CPSM formats are CT32 and CT16(S).
		if (cpsm != PSMCT32)
			desc.texa = registers.texa;
		else
			desc.tex0.desc.CSA &= 15;

		if (psm == PSMT8 || psm == PSMT8H)
			csa_mask = 0xffffu;
		else
			csa_mask = 1u;

		csa_mask <<= uint32_t(desc.tex0.desc.CSA);

		// For 32-bit color, read upper CLUT bank as well.
		if (cpsm == PSMCT32)
		{
			csa_mask &= 0xffff;
			csa_mask |= csa_mask << 16;
		}

		// Lock the current CLUT upload as sensitive.
		renderer.mark_clut_read(render_pass.clut_instance);
	}
	else
	{
		// Don't care about palette.
		desc.tex0.desc.CPSM = 0;
		desc.tex0.desc.CSA = 0;
		// TODO: May be possible to replace TEXA with image view swizzle if 0 or 0xff.
		// 0x80 is more common alpha value on PS2 though, so probably not worth the hassle.
		if (psm != PSMCT32 && psm != PSMZ32)
			desc.texa = registers.texa;
	}

	// Only affects shading
	desc.tex0.desc.TCC = 0;
	desc.tex0.desc.TFX = 0;

	// Only affects palette upload
	desc.tex0.desc.CBP = 0;
	desc.tex0.desc.CSM = 0;
	desc.tex0.desc.CLD = 0;

	// As a general rule we should cache a texture long term which allows us to track COPY hazards properly,
	// but in feedback scenarios where there is overlap between
	// the UV BB and rendering BB, we temporarily suspend hazard tracking until we can prove a well-defined
	// rendering pattern where render region and sampling region is disjoint.
	bool long_term_cache_texture = true;
	// Not cached long term, but the pages it samples are checked for this
	// pass's writes (texture_page_rects_read_uv).
	bool track_source_pages = false;

	if (feedback_mode == FBFeedbackMode::Sliced)
	{
		// If game explicitly clamps the rect to a small region, it's likely doing well-defined feedbacks.
		// E.g. Tales of Abyss main menu ping-pong blurs.
		// This code is quite flawed, and I'm not sure what the correct solution is yet.
		if (PRIMType(prim.desc.PRIM) == PRIMType::Sprite)
		{
			// If game is using sprites, it's more likely than not it's doing explicit mip blurs, etc, so cache those.
			// The main problem we always want to avoid is heavy random triangle soup geometry that does feedback.
			long_term_cache_texture = !render_pass.current_primitive_is_channel_shuffle;

			// Very crude heuristic. Some games have full-screen warping effects where
			// they intend to render small sprites at a bias. If we force hazards in this case, performance collapses.
			// Very strange not to use triangles here, but this heuristic should pick up these cases.
			// For geniune mip-mapping scenarios, FBW will likely not be large (>= 256 pixels),
			// and tiny primitives are likely not used.
			if (long_term_cache_texture &&
			    ctx.frame.desc.FBW >= 4 &&
			    uv_bb.z - uv_bb.x < 16 && uv_bb.w - uv_bb.y < 16 &&
			    bb.z - bb.x < 16 && bb.w - bb.y < 16)
			{
				// If the BB and UV_BB are very far part, over a page's worth, we are probably relying on proper feedback
				// and not a simple warp effect.
				ivec4 hazard_bb = {
					std::max<int>(uv_bb.x, bb.x),
						std::max<int>(uv_bb.y, bb.y),
						std::min<int>(uv_bb.z, bb.z),
						std::min<int>(uv_bb.w, bb.w) };

				long_term_cache_texture = (hazard_bb.z + 64 < hazard_bb.x) || (hazard_bb.w + 64 < hazard_bb.y);

				// A sprite sampling 32 or more pixels clear of where it draws is
				// not a warp sampling at a bias, but a chain reading what an
				// earlier sprite wrote (a downsample, a blur ping-pong): the GS
				// reads that write. Its own pages are checked, so the pass ends
				// only when they were written in it, and warps, sampling a few
				// pixels away, keep the copy from before the pass.
				if (!long_term_cache_texture)
				{
					int gap = std::max<int>(std::max<int>(uv_bb.x - bb.z, bb.x - uv_bb.z),
					                        std::max<int>(uv_bb.y - bb.w, bb.y - uv_bb.w));
					track_source_pages = gap >= 32;
				}
			}

			if (long_term_cache_texture && desc.tex1.desc.MMAG)
			{
				// Check case for in-place blur. If a texture is being sampled at a very tiny bias with linear filter, assume
				// the game is abusing some texcache behavior to make it work somehow, or at least look okay.
				// It tends to look very broken, especially when using SSAA textures.
				int u_offset = std::abs(uv_bb.x - bb.x);
				int v_offset = std::abs(uv_bb.y - bb.y);
				/* For linear filter, UV bb is generally 2 extra pixels;
				 * fewer on an axis sampled on texel centres, or at the
				 * texture's edge. The bias is a few taps. */
				int u_extra = (uv_bb.z - uv_bb.x) - (bb.z - bb.x);
				int v_extra = (uv_bb.w - uv_bb.y) - (bb.w - bb.y);

				if (u_offset <= 4 && v_offset <= 4 &&
				    u_extra >= 0 && u_extra <= 2 && v_extra >= 0 && v_extra <= 2)
					long_term_cache_texture = false;
			}
		}
		else if (desc.clamp.desc.WMS == CLAMPBits::REGION_CLAMP && desc.clamp.desc.WMT == CLAMPBits::REGION_CLAMP)
		{
			ivec4 clamped_uv_bb = {
					int(desc.clamp.desc.MINU),
					int(desc.clamp.desc.MINV),
					int(desc.clamp.desc.MAXU),
					int(desc.clamp.desc.MAXV) };

			ivec4 hazard_bb = {
					std::max<int>(clamped_uv_bb.x, bb.x),
					std::max<int>(clamped_uv_bb.y, bb.y),
					std::min<int>(clamped_uv_bb.z, bb.z),
					std::min<int>(clamped_uv_bb.w, bb.w) };

			long_term_cache_texture = hazard_bb.x > hazard_bb.z || hazard_bb.y > hazard_bb.w;
		}
		else
		{
			if (render_pass.last_triangle_is_parallelogram_candidate)
			{
				// Questionable heuristic. If it looks like we're going to be rendering sprites, be a bit more aggressive.
				ivec4 hazard_bb = {
					std::max<int>(uv_bb.x, bb.x),
						std::max<int>(uv_bb.y, bb.y),
						std::min<int>(uv_bb.z, bb.z),
						std::min<int>(uv_bb.w, bb.w) };

				long_term_cache_texture = hazard_bb.x > hazard_bb.z || hazard_bb.y > hazard_bb.w;
			}
			else
			{
				// Questionable, but it seems almost impossible to do this correctly and fast.
				// Need to emulate the PS2 texture cache exactly, which is just insane.
				// This should be fine in most cases.
				long_term_cache_texture = false;
			}
		}
	}
	else if (feedback_mode == FBFeedbackMode::BypassHazards)
	{
		// Only hold this texture for the duration of the render pass.
		long_term_cache_texture = false;
	}

	uint32_t TW = uint32_t(desc.tex0.desc.TW);
	uint32_t TH = uint32_t(desc.tex0.desc.TH);
	uint32_t width = 1u << TW;
	uint32_t height = 1u << TH;

	auto page_height = get_data_structure(psm).page_height;

	if (render_pass.is_potential_feedback &&
	    width > uint32_t(desc.tex0.desc.TBW) * PGS_BUFFER_WIDTH_SCALE &&
	    desc.tex0.desc.TBW != 0 &&
	    height > page_height)
	{
		// Speculate that we can clamp the image region.
		// This is mostly a performance workaround, especially when using SSAA textures.
		// Only do this if height is large enough that stride is even meaningful.
		if (desc.clamp.desc.WMS == CLAMPBits::CLAMP || desc.clamp.desc.WMS == CLAMPBits::REPEAT)
		{
			desc.clamp.desc.WMS = CLAMPBits::REGION_CLAMP;
			desc.clamp.desc.MINU = 0;
			desc.clamp.desc.MAXU = uint32_t(desc.tex0.desc.TBW * PGS_BUFFER_WIDTH_SCALE) - 1;
		}
		else if (desc.clamp.desc.WMS == CLAMPBits::REGION_CLAMP)
		{
			desc.clamp.desc.MINU = std::min<uint32_t>(desc.clamp.desc.MINU, desc.tex0.desc.TBW * PGS_BUFFER_WIDTH_SCALE - 1);
			desc.clamp.desc.MAXU = std::min<uint32_t>(desc.clamp.desc.MAXU, desc.tex0.desc.TBW * PGS_BUFFER_WIDTH_SCALE - 1);
		}
	}

	// In sliced mode with clamping, we can clamp harder based on uv_bb.
	// In this path, we're guaranteed to not hit wrapping with region clamp.
	// For repeat, give up. Should not happen (hopefully).
	if (feedback_mode == FBFeedbackMode::Sliced && long_term_cache_texture &&
	    desc.clamp.desc.WMS != CLAMPBits::REGION_REPEAT &&
	    desc.clamp.desc.WMT != CLAMPBits::REGION_REPEAT)
	{
		// Narrow the texture size for purposes of reducing load, since we'll be discarding this texture right away.
		if (desc.clamp.desc.WMS == CLAMPBits::REGION_CLAMP)
		{
			// Further clamp the range.
			desc.clamp.desc.MINU = std::max<int>(
					int(desc.clamp.desc.MINU), std::min<int>(uv_bb.x, int(desc.clamp.desc.MAXU)));
			desc.clamp.desc.MAXU = std::min<int>(
					int(desc.clamp.desc.MAXU), std::max<int>(uv_bb.z, int(desc.clamp.desc.MINU)));
		}
		else if (desc.clamp.desc.WMS == CLAMPBits::CLAMP || (uv_bb.z < int(width) && uv_bb.x >= 0))
		{
			// Invent a clamp.
			// If we have repeat, we must observe those semantics accurately.
			desc.clamp.desc.WMS = CLAMPBits::REGION_CLAMP;
			desc.clamp.desc.MINU = std::max<int>(0, uv_bb.x);
			desc.clamp.desc.MAXU = std::min<int>(int(width) - 1, uv_bb.z);
		}

		if (desc.clamp.desc.WMT == CLAMPBits::REGION_CLAMP)
		{
			// Further clamp the range.
			desc.clamp.desc.MINV = std::max<int>(
					int(desc.clamp.desc.MINV), std::min<int>(uv_bb.y, int(desc.clamp.desc.MAXV)));
			desc.clamp.desc.MAXV = std::min<int>(
					int(desc.clamp.desc.MAXV), std::max<int>(uv_bb.w, int(desc.clamp.desc.MINV)));
		}
		else if (desc.clamp.desc.WMT == CLAMPBits::CLAMP || (uv_bb.w < int(height) && uv_bb.y >= 0))
		{
			// Invent a clamp.
			// If we have repeat, we must observe those semantics accurately.
			desc.clamp.desc.WMT = CLAMPBits::REGION_CLAMP;
			desc.clamp.desc.MINV = std::max<int>(0, uv_bb.y);
			desc.clamp.desc.MAXV = std::min<int>(int(height) - 1, uv_bb.w);
		}
	}

	// Ignore {MIN,MAX}{U,V} if region modes are not used.
	if (!desc.clamp.desc.has_horizontal_region())
	{
		// Normalize these so we don't create duplicate textures for different clamp modes.
		desc.clamp.desc.MINU = 0;
		desc.clamp.desc.MAXU = 0;
		desc.clamp.desc.WMS = CLAMPBits::CLAMP;
	}

	if (!desc.clamp.desc.has_vertical_region())
	{
		// Normalize these so we don't create duplicate textures for different clamp modes.
		desc.clamp.desc.MINV = 0;
		desc.clamp.desc.MAXV = 0;
		desc.clamp.desc.WMT = CLAMPBits::CLAMP;
	}

	// No point in uploading mips if we never access it.
	if (!desc.tex1.desc.mmin_has_mipmap() || hacks.disable_mipmaps)
		desc.tex1.desc.MXL = 0;

	// Memoize this computation.
	state_tracker.tex.rect = desc.rect = GSRenderer::compute_effective_texture_rect(desc);
	state_tracker.tex.levels[0].base = rr5_render_texture_base(desc.tex0.bits, field_display_width);
	state_tracker.tex.levels[0].stride = desc.tex0.desc.TBW;

	if (desc.rect.levels >= 2)
	{
		desc.miptbp1_3.desc.TBP1 = state_tracker.tex.levels[1].base = ctx.miptbl_1_3.desc.TBP1;
		desc.miptbp1_3.desc.TBW1 = state_tracker.tex.levels[1].stride = ctx.miptbl_1_3.desc.TBW1;
	}

	if (desc.rect.levels >= 3)
	{
		desc.miptbp1_3.desc.TBP2 = state_tracker.tex.levels[2].base = ctx.miptbl_1_3.desc.TBP2;
		desc.miptbp1_3.desc.TBW2 = state_tracker.tex.levels[2].stride = ctx.miptbl_1_3.desc.TBW2;
	}

	if (desc.rect.levels >= 4)
	{
		desc.miptbp1_3.desc.TBP3 = state_tracker.tex.levels[3].base = ctx.miptbl_1_3.desc.TBP3;
		desc.miptbp1_3.desc.TBW3 = state_tracker.tex.levels[3].stride = ctx.miptbl_1_3.desc.TBW3;
	}

	if (desc.rect.levels >= 5)
	{
		desc.miptbp4_6.desc.TBP1 = state_tracker.tex.levels[4].base = ctx.miptbl_4_6.desc.TBP1;
		desc.miptbp4_6.desc.TBW1 = state_tracker.tex.levels[4].stride = ctx.miptbl_4_6.desc.TBW1;
	}

	if (desc.rect.levels >= 6)
	{
		desc.miptbp4_6.desc.TBP2 = state_tracker.tex.levels[5].base = ctx.miptbl_4_6.desc.TBP2;
		desc.miptbp4_6.desc.TBW2 = state_tracker.tex.levels[5].stride = ctx.miptbl_4_6.desc.TBW2;
	}

	if (desc.rect.levels >= 7)
	{
		desc.miptbp4_6.desc.TBP3 = state_tracker.tex.levels[6].base = ctx.miptbl_4_6.desc.TBP3;
		desc.miptbp4_6.desc.TBW3 = state_tracker.tex.levels[6].stride = ctx.miptbl_4_6.desc.TBW3;
	}

	// Only affects shading.
	desc.tex1.desc.LCM = 0;
	desc.tex1.desc.MMAG = 0;
	desc.tex1.desc.MMIN = 0;
	desc.tex1.desc.MTBA = 0;
	desc.tex1.desc.L = 0;
	desc.tex1.desc.K = 0;

	update_texture_page_rects();

	// Be quite conservative when we decide to attempt super sampled textures.
	// This is mostly only useful in:
	// - Correctly resolving per-pixel effects which use some form of pixel testing.
	// - Preserving per sample data during blit passes, etc.
	if (desc.rect.levels == 1 && (super_sampled_textures || super_sampled_copies) &&
	    get_bits_per_pixel(desc.tex0.desc.PSM) >= 8 &&
	    PRIMType(prim.desc.PRIM) == PRIMType::Sprite &&
	    tracker.texture_may_super_sample(state_tracker.tex.page_rects[0]))
	{
		desc.samples = 1u << (sampling_rate_x_log2 + sampling_rate_y_log2);
	}

	Util::Hasher hasher;
	hasher.u64(desc.tex0.bits);
	hasher.u64(desc.tex1.bits);
	hasher.u64(desc.texa.bits);
	hasher.u64(desc.miptbp1_3.bits);
	hasher.u64(desc.miptbp4_6.bits);
	hasher.u64(desc.clamp.bits);
	// Palette bank needs to be part of hash key.
	// If the same texture is being used with different palettes things break really fast.
	// We need to be able to hold different variants of the same texture in the memoization structure.
	// The page tracker never keeps more than one variant alive however, so the multiple variants only
	// live as long as we can maintain the render pass.
	hasher.u64(desc.palette_bank);
	hasher.u32(desc.samples);
	RenderPassState::TextureStateToLocalIndex *cached_index = render_pass.texture_map.find(hasher.get());

	// For explicit feedback, we have to be super careful, and we skip these checks.
	// This is mostly relevant for potential feedback and textures placed at an address
	// slightly above the frame buffer pointer for whatever reason.
	bool skip_hazard_checks = cached_index && cached_index->valid &&
	                          cached_index->valid_at_texflush == state_tracker.texflush_counter &&
	                          feedback_mode == FBFeedbackMode::None;

	if (!skip_hazard_checks)
	{
		if (render_pass.is_potential_feedback)
		{
			// Only keep this alive until end of render pass, or a copy hazard occurs.
			long_term_cache_texture = false;
			texture_page_rects_read_region(uv_bb);
		}
		else if (long_term_cache_texture)
		{
			texture_page_rects_read_full();
		}
		else if (track_source_pages)
		{
			texture_page_rects_read_uv(uv_bb);
		}

		// The render pass might have been flushed, have to requery.
		cached_index = render_pass.texture_map.find(hasher.get());

		// We started long-term, but now we're rendering on top of it in sliced mode, cannot use this reference.
		if (cached_index && cached_index->valid && cached_index->long_term && !long_term_cache_texture)
		{
			texture_page_rects_read_full();
			cached_index = render_pass.texture_map.find(hasher.get());
		}
	}

	if (!long_term_cache_texture)
		render_pass.has_hazardous_short_term_texture_caching = true;

	if (state_tracker.last_texture_index != UINT32_MAX &&
	    !render_pass.tex_infos.empty() &&
	    state_tracker.last_texture_descriptor == desc)
	{
		state_tracker.last_texture_index_valid_at_texflush = state_tracker.texflush_counter;
		if (cached_index && cached_index->valid)
			cached_index->valid_at_texflush = state_tracker.texflush_counter;
		return state_tracker.last_texture_index;
	}

	uint32_t texture_index;

	if (cached_index && cached_index->valid)
	{
		texture_index = cached_index->index;
	}
	else
	{
		// If we're not caching in the page tracker, we have to at least do hazard tracking on the first read from VRAM.
		// Any subsequent read from this texture will ignore hazard tracking.
		if (render_pass.is_potential_feedback)
			texture_page_rects_read_safe_region();
		else if (!long_term_cache_texture || skip_hazard_checks)
			texture_page_rects_read_full();

		if (long_term_cache_texture)
		{
			// Framebuffer textures should be analyzed properly.
			// It's very unlikely that these textures will persist across multiple render passes anyway.
			// For very large textures that are probably not 1k in reality should also get analysis passes.
			// Update long_term_cache_texture after setting hazardous_short_term, since this
			// is purely done for optimization purposes, and not due to potential feedback.
			uint32_t pixel_count = desc.rect.width * desc.rect.height;
			const uint32_t pixel_threshold = tracker.texture_may_super_sample(state_tracker.tex.page_rects[0]) ?
			                                 128 * 128 : 512 * 512;

			// If width/height is larger than the stride, and the stride matters,
			// it's a good sign that the texture is not really this large. Opt-in to sampler feedback.
			if (desc.rect.levels == 1 &&
			    (pixel_count > pixel_threshold || desc.rect.width >= 1024 || desc.rect.height >= 1024 ||
			     (desc.rect.width > desc.tex0.desc.TBW * 64 && desc.rect.height > page_height)))
			{
				long_term_cache_texture = false;
				render_pass.has_optimized_short_term_texture_caching = true;
			}
		}

		Vulkan::ImageHandle image = tracker.find_cached_texture(hasher.get());
		if (!image)
		{
			desc.hash = hasher.get();
			image = renderer.create_cached_texture(desc);

			// Long-term references can persist across render passes, and intended for normal resource textures.
			// They will generally be invalidated when it's overwritten by a copy or FB write.
			if (long_term_cache_texture)
			{
				if (desc.samples == 1 && desc.rect.levels == 1 &&
				    state_tracker.tex.page_rects[0].page_width == 1 &&
				    state_tracker.tex.page_rects[0].page_height == 1)
				{
					state_tracker.last_cpu_compatible_cache_TBP0 = rr5_render_texture_base(desc.tex0.bits, field_display_width);
				}
				else
					state_tracker.last_cpu_compatible_cache_TBP0 = UINT32_MAX;

				// Super-sampled textures also need cache invalidation and WAR tracking.
				// The tracker only promotes single-sampled images to CPU uploads.
				if (tracker.register_cached_texture(state_tracker.tex.page_rects, desc.rect.levels,
				                                   csa_mask, render_pass.clut_instance,
				                                   hasher.get(), image) == PageTracker::UploadStrategy::CPU)
				{
					renderer.promote_cached_texture_upload_cpu(state_tracker.tex.page_rects[0]);
				}
			}
			else
			{
				// Potential feedback textures are handled explicitly w.r.t. FB hazards,
				// but we still need to consider potential copy hazards.
				tracker.register_short_term_cached_texture(state_tracker.tex.page_rects, desc.rect.levels, hasher.get());
				recycle_image_handle(image);
			}

			renderer.commit_cached_texture(render_pass.tex_infos.size(),
			                               desc.rect.levels == 1 && !long_term_cache_texture);
		}

		texture_index = render_pass.tex_infos.size();

		if (cached_index)
		{
			cached_index->valid_at_texflush = state_tracker.texflush_counter;
			cached_index->index = texture_index;
			cached_index->valid = true;
		}
		else
		{
			render_pass.texture_map.emplace_replace(hasher.get(), texture_index,
				state_tracker.texflush_counter, long_term_cache_texture);
		}

		TextureInfo info = {};
		info.view = &image->get_view();
		info.info.sizes = vec4{ float(width), float(height),
		                        1.0f / float(info.view->get_view_width()),
		                        1.0f / float(info.view->get_view_height()) };

		if (uint32_t(desc.clamp.desc.WMS) == CLAMPBits::CLAMP)
		{
			info.info.region.x = 0.0f;
			info.info.region.z = float(info.view->get_view_width()) - 1.0f;
		}
		else if (uint32_t(desc.clamp.desc.WMS) == CLAMPBits::REGION_CLAMP)
		{
			info.info.region.x = float(uint32_t(desc.clamp.desc.MINU));
			info.info.region.z = float(uint32_t(desc.clamp.desc.MAXU));
		}

		if (uint32_t(desc.clamp.desc.WMT) == CLAMPBits::CLAMP)
		{
			info.info.region.y = 0.0f;
			info.info.region.w = float(info.view->get_view_height()) - 1.0f;
		}
		else if (uint32_t(desc.clamp.desc.WMT) == CLAMPBits::REGION_CLAMP)
		{
			info.info.region.y = float(uint32_t(desc.clamp.desc.MINV));
			info.info.region.w = float(uint32_t(desc.clamp.desc.MAXV));
		}

		info.info.bias.x = -float(desc.rect.x) * info.info.sizes.z;
		info.info.bias.y = -float(desc.rect.y) * info.info.sizes.w;

		info.info.arrayed = int(desc.samples > 1);
		info.info.flags = long_term_cache_texture ? TEX_INFO_LONG_TERM_REFERENCE : 0;
		if (info.info.arrayed)
			render_pass.tex_infos_has_super_samples = true;

		// A palette texture's texels are indices, bytes of memory rather than
		// colours: in an 8- or 4-bit view of what was drawn at 32 bits, the
		// texel beside one is another channel or another pixel, so blending or
		// resampling across texels mixes bytes that do not belong together.
		// Sample k of the texel is sample k of the byte, so read that one.
		if (info.info.arrayed && is_palette_format(psm))
			info.info.flags |= TEX_INFO_FORCE_SAMPLE_MAPPING;

		render_pass.tex_infos.push_back(info);
		{
			TextureSource source;
			source.tex0 = ctx.tex0.desc;
			source.clamp = desc.clamp.desc;
			render_pass.tex_sources.push_back(source);
		}
		render_pass.held_images.push_back(std::move(image));
	}

	state_tracker.last_texture_descriptor = desc;
	state_tracker.last_texture_index = texture_index;
	state_tracker.last_texture_index_valid_at_texflush = state_tracker.texflush_counter;
	state_tracker.texflush_counter_pending = false;
	return texture_index;
}

void GSInterface::drawing_kick_update_state(FBFeedbackMode feedback_mode, const ivec4 &uv_bb, const ivec4 &bb)
{
	if (!get_and_clear_dirty_flag(STATE_DIRTY_PRIM_TEMPLATE_BIT))
		return;

	Reg64<PRIMBits> &prim = registers.prim;
	ContextState &ctx = rendering_context(prim.desc.CTXT);

	PrimitiveTemplate &p = state_tracker.prim_template;
	p = {};

	if (prim.desc.TME)
	{
		// The half of the kick that needs the device: it consults the texture
		// cache, which owns GPU images. Everything else in the kick -- assembly,
		// snapping, cull, bounding boxes -- needs neither the cache nor Vulkan,
		// and is what could in principle run on the producer thread. Splitting
		// the two decides whether that is worth doing, and the ratio inverts
		// between games: measured here, NFSU2 is 15% texture and 85% assembly,
		// Tekken Tag is 81% texture and 19% assembly.
		uint32_t tex_index;
		{
			PROFILE_SCOPE(ZONE_GS_KICKTEX);
			tex_index = drawing_kick_update_texture(feedback_mode, uv_bb, bb);
		}
		p.tex = tex_index << TEX_TEXTURE_INDEX_OFFSET;
		p.tex |= ctx.tex1.desc.MMAG == TEX1Bits::LINEAR ? TEX_SAMPLER_MAG_LINEAR_BIT : 0;
		p.tex |= ctx.clamp.desc.has_horizontal_clamp() ? TEX_SAMPLER_CLAMP_S_BIT : 0;
		p.tex |= ctx.clamp.desc.has_vertical_clamp() ? TEX_SAMPLER_CLAMP_T_BIT : 0;

		if (tex_index < MaxTextures)
		{
			TexInfo &info = render_pass.tex_infos[tex_index].info;
			if (info.arrayed)
			{
				p.tex |= TEX_PER_SAMPLE_BIT;
				if ((info.flags & TEX_INFO_FORCE_SAMPLE_MAPPING) != 0)
					p.tex |= TEX_SAMPLE_MAPPING_BIT;
			}
		}

		if (ctx.tex1.desc.mmin_has_mipmap() && !hacks.disable_mipmaps)
		{
			p.tex2 = ctx.tex1.desc.LCM << TEX2_FIXED_LOD_OFFSET;
			p.tex2 |= ctx.tex1.desc.L << TEX2_L_OFFSET;
			p.tex2 |= ctx.tex1.desc.K << TEX2_K_OFFSET;
			p.tex |= ctx.tex1.desc.MXL << TEX_MAX_MIP_LEVEL_OFFSET;

			switch (ctx.tex1.desc.MMIN)
			{
			case TEX1Bits::LINEAR:
				p.tex |= TEX_SAMPLER_MIN_LINEAR_BIT;
				break;
			case TEX1Bits::NEAREST_MIPMAP_LINEAR:
				p.tex |= TEX_SAMPLER_MIPMAP_LINEAR_BIT;
				break;
			case TEX1Bits::LINEAR_MIPMAP_NEAREST:
				p.tex |= TEX_SAMPLER_MIN_LINEAR_BIT;
				break;
			case TEX1Bits::LINEAR_MIPMAP_LINEAR:
				p.tex |= TEX_SAMPLER_MIN_LINEAR_BIT | TEX_SAMPLER_MIPMAP_LINEAR_BIT;
				break;
			default:
				break;
			}
		}
		else
		{
			// Always flag fixed LOD so we can do early perspective divide.
			p.tex2 = 1u << TEX2_FIXED_LOD_OFFSET;
		}

		if ((p.tex & (1u << (TEX_TEXTURE_INDEX_BITS - 1))) != 0)
		{
			p.tex2 |= registers.texa.desc.AEM << TEX2_FEEDBACK_AEM_OFFSET;
			p.tex2 |= registers.texa.desc.TA0 << TEX2_FEEDBACK_TA0_OFFSET;
			p.tex2 |= registers.texa.desc.TA1 << TEX2_FEEDBACK_TA1_OFFSET;
		}
	}

	// Update state after updating texture state, since reading a texture may cause a flush,
	// which resets the state vectors.
	p.state = drawing_kick_update_state_vector() << STATE_INDEX_BIT_OFFSET;

	if (ctx.test.desc.ZTE == TESTBits::ZTE_ENABLED)
	{
		if (ctx.test.desc.has_z_test())
		{
			p.state |= 1u << STATE_BIT_Z_TEST;
			p.state |= ctx.test.desc.ZTST == TESTBits::ZTST_GREATER ? (1u << STATE_BIT_Z_TEST_GREATER) : 0;
		}

		// It's possible to use alpha test as a quirky way to disable Z writes.
		bool implied_z_mask = ctx.test.desc.ATE != 0 &&
		                      ctx.test.desc.ATST == ATST_NEVER &&
		                      ctx.test.desc.AFAIL != AFAIL_ZB_ONLY;

		if (!implied_z_mask && ctx.zbuf.desc.ZMSK == 0)
			p.state |= 1u << STATE_BIT_Z_WRITE;
	}

	bool color_write_needs_previous_pixels = false;

	// AA1 implies alpha-blending of some sort.
	if (prim.desc.ABE || prim.desc.AA1)
	{
		// If any of the blend factors use dst color, it's not opaque.
		// It's still possible to abuse blender to do extra math while remaining opaque.
		if (ctx.alpha.desc.A == BLEND_RGB_DEST ||
		    ctx.alpha.desc.B == BLEND_RGB_DEST ||
		    ctx.alpha.desc.C == BLEND_ALPHA_DEST ||
		    ctx.alpha.desc.D == BLEND_RGB_DEST)
		{
			color_write_needs_previous_pixels = true;
		}
	}

	if (ctx.test.desc.DATE)
	{
		color_write_needs_previous_pixels = true;
	}
	else if (ctx.test.desc.ATE && ctx.test.desc.ATST != ATST_ALWAYS)
	{
		// ATST of NEVER will usually trigger a degenerate primitive.
		// If this primitive cannot write Z, an AFAIL of FB_ONLY is completely irrelevant.
		bool can_write_z = (p.state & (1u << STATE_BIT_Z_WRITE)) != 0u;
		bool can_mask_color = ctx.test.desc.AFAIL != AFAIL_FB_ONLY;
		bool can_mask_z = can_write_z && ctx.test.desc.AFAIL != AFAIL_ZB_ONLY;
		if (can_mask_color || can_mask_z)
			color_write_needs_previous_pixels = true;
	}

	// FBMASK is in a similar situation where we might not be considered OPAQUE, but if all primitives
	// in a pass use the same FBMASK, we can be considered opaque. Need to defer this decision until triangle setup time.

	// If we're in a feedback situation,
	// we cannot be opaque since sampling a texture essentially becomes blending.
	if ((render_pass.is_color_feedback || render_pass.is_depth_feedback) && feedback_mode == FBFeedbackMode::Pixel)
		color_write_needs_previous_pixels = true;

	// If OPAQUE, the frame buffer color content is fully written if Z test passes.
	// Final output does not depend on previous color data at all.
	if (!color_write_needs_previous_pixels)
		p.state |= 1u << STATE_BIT_OPAQUE;

	// Points and Sprites don't get AA1.
	// I assume blending still happens (since AA1 implies blending),
	// but we won't compute any fancy coverage.
	if (prim.desc.enables_aa1())
	{
		p.state |= 1u << STATE_BIT_MULTISAMPLE;
		render_pass.has_aa1 = true;
	}

	if (registers.scanmsk.desc.has_mask())
	{
		p.state |= 1u << (STATE_BIT_SCANMSK_EVEN + registers.scanmsk.desc.MSK - SCANMSKBits::MSK_SKIP_EVEN);
		render_pass.has_scanmsk = true;

		// Heuristic to catch known games that hit this.
		// If game is rendering a tall scanmsk-ed primitive, assume this is needed.
		if (bb.y + 400 < bb.w)
		{
			// Somewhat of a hack to avoid having to turn off force_progressive manually.
			// Scanmask punches a hole in the progressive assumption.
			state_tracker.has_complex_scanmsk_timeout = 4;
		}
	}

	if (!prim.desc.FST)
		p.state |= 1u << STATE_BIT_PERSPECTIVE;
	if (prim.desc.IIP)
		p.state |= 1u << STATE_BIT_IIP;
	if (prim.desc.FIX)
		p.state |= 1u << STATE_BIT_FIX;

	/* Everything in the per-primitive record that a state change decides.
	 * The bounding box and the topology bits are the primitive's own and
	 * are filled in at the kick. */
	{
		PrimitiveAttribute &base = state_tracker.prim_attr_base;
		base.tex = p.tex;
		base.tex2 = p.tex2;
		base.state = p.state;
		base.fbmsk = ctx.frame.desc.FBMSK;
		base.fogcol = registers.fogcol.words[0];
		base.alpha = (ctx.alpha.desc.FIX << ALPHA_AFIX_OFFSET) |
		             (ctx.test.desc.AREF << ALPHA_AREF_OFFSET);
	}
}

PageRect GSInterface::compute_fb_rect() const
{
	const RenderPassState::Instance &inst = render_pass.instances[render_pass.current_instance];
	// We know this BB is not degenerate already.
	assert(inst.bb.x <= inst.bb.z);
	assert(inst.bb.y <= inst.bb.w);
	ivec4 bb_page = { inst.bb.x >> int32_t(inst.fb_page_width_log2),
	                  inst.bb.y >> int32_t(inst.fb_page_height_log2),
	                  inst.bb.z >> int32_t(inst.fb_page_width_log2),
	                  inst.bb.w >> int32_t(inst.fb_page_height_log2) };

	PageRect page = {};

	page.base_page = inst.frame.desc.page(vram_size);
	page.page_width = bb_page.z - bb_page.x + 1;
	page.page_height = bb_page.w - bb_page.y + 1;

	// We may benefit from sub-page FB write tracking.
	// Don't enter this path by default, since it's more expensive to setup.
	// It assumes we'll need sub-block tracking.
	if (page.page_width == 1 && page.page_height == 1)
	{
		return compute_page_rect(inst.frame.desc.page(vram_size) * PGS_BLOCKS_PER_PAGE,
		                         inst.bb.x, inst.bb.y, inst.bb.z - inst.bb.x + 1,
		                         inst.bb.w - inst.bb.y + 1, inst.frame.desc.FBW,
		                         inst.frame.desc.PSM);
	}

	page.page_stride = inst.frame.desc.FBW;
	page.base_page += bb_page.x + bb_page.y * page.page_stride;
	page.block_mask = UINT32_MAX;
	page.write_mask = psm_word_write_mask(inst.frame.desc.PSM);

	return page;
}

PageRect GSInterface::compute_z_rect() const
{
	const RenderPassState::Instance &inst = render_pass.instances[render_pass.current_instance];
	// We know this BB is not degenerate already.
	assert(inst.bb.x <= inst.bb.z);
	assert(inst.bb.y <= inst.bb.w);
	ivec4 bb_page = { inst.bb.x >> int32_t(inst.z_page_width_log2),
	                  inst.bb.y >> int32_t(inst.z_page_height_log2),
	                  inst.bb.z >> int32_t(inst.z_page_width_log2),
	                  inst.bb.w >> int32_t(inst.z_page_height_log2) };

	PageRect page = {};

	page.base_page = inst.zbuf.desc.page(vram_size);
	page.page_width = bb_page.z - bb_page.x + 1;
	page.page_height = bb_page.w - bb_page.y + 1;

	// We may benefit from sub-page FB write tracking.
	// Don't enter this path by default, since it's more expensive to setup.
	// It assumes we'll need sub-block tracking.
	if (page.page_width == 1 && page.page_height == 1)
	{
		return compute_page_rect(inst.zbuf.desc.page(vram_size) * PGS_BLOCKS_PER_PAGE,
		                         inst.bb.x, inst.bb.y, inst.bb.z - inst.bb.x + 1,
		                         inst.bb.w - inst.bb.y + 1, inst.frame.desc.FBW,
		                         inst.zbuf.desc.PSM | ZBUFBits::PSM_MSB);
	}

	page.page_stride = inst.frame.desc.FBW;
	page.base_page += bb_page.x + bb_page.y * page.page_stride;
	page.block_mask = UINT32_MAX;
	page.write_mask = psm_word_write_mask(inst.zbuf.desc.PSM);

	return page;
}

bool GSInterface::draw_is_degenerate()
{
	if (!get_and_clear_dirty_flag(STATE_DIRTY_DEGENERATE_BIT))
		return state_tracker.degenerate_draw;

	Reg64<PRIMBits> &prim = registers.prim;
	ContextState &ctx = rendering_context(prim.desc.CTXT);

	// Degenerate scissor.
	if (ctx.scissor.desc.SCAX0 > ctx.scissor.desc.SCAX1 ||
	    ctx.scissor.desc.SCAY0 > ctx.scissor.desc.SCAY1)
	{
		state_tracker.degenerate_draw = true;
		return true;
	}

	// We never pass the depth test.
	if (ctx.test.desc.ZTE == TESTBits::ZTE_ENABLED && ctx.test.desc.ZTST == TESTBits::ZTST_NEVER)
	{
		state_tracker.degenerate_draw = true;
		return true;
	}

	// We force alpha test to fail, and fail mode is to keep FB contents -> no side effects.
	if (ctx.test.desc.ATE && ctx.test.desc.ATST == ATST_NEVER && ctx.test.desc.AFAIL == AFAIL_KEEP)
	{
		state_tracker.degenerate_draw = true;
		return true;
	}

	// If ATEST_NEVER is used, it functions like a secondary write mask.
	// Compute the effective static write mask, and figure out if we can discard the primitive.
	uint32_t fbmsk = ctx.frame.desc.FBMSK;
	uint32_t zmsk = ctx.zbuf.desc.ZMSK;

	if (ctx.frame.desc.PSM == PSMCT24 || ctx.frame.desc.PSM == PSMZ24)
		fbmsk |= 0xff << 24;

	if (ctx.test.desc.ATE && ctx.test.desc.ATST == ATST_NEVER)
	{
		switch (ctx.test.desc.AFAIL)
		{
		case AFAIL_ZB_ONLY:
			// Only Z is written.
			fbmsk |= UINT32_MAX;
			break;

		case AFAIL_KEEP:
			// Nothing is written. Obvious degenerate draw.
			fbmsk |= UINT32_MAX;
			zmsk |= 1;
			break;

		case AFAIL_FB_ONLY:
			// RGBA is written.
			zmsk |= 1;
			break;

		case AFAIL_RGB_ONLY:
			// RGB is written. A is masked. For 24-bit, A masking is implied.
			fbmsk |= 0xff << 24;
			break;

		default:
			break;
		}
	}

	// Color is effectively masked here, functioning as a noop.
	if (prim.desc.ABE && ctx.alpha.desc.D == BLEND_RGB_DEST && ctx.alpha.desc.A == ctx.alpha.desc.B)
		fbmsk |= 0xffffff;

	// Any write is ignored. PS2 rendering does not have side effects.
	// Undefined ZTE seems to mean ignore depth completely.

	bool read_only_color = fbmsk == UINT32_MAX;
	bool read_only_depth = zmsk || ctx.test.desc.ZTE == TESTBits::ZTE_UNDEFINED;
	state_tracker.degenerate_draw = read_only_color && read_only_depth;
	return state_tracker.degenerate_draw;
}

bool GSInterface::state_is_z_sensitive() const
{
	const Reg64<PRIMBits> &prim = registers.prim;
	const ContextState &ctx = rendering_context(prim.desc.CTXT);

	if (ctx.test.desc.ZTE == TESTBits::ZTE_ENABLED)
	{
		// We need to read depth.
		if (ctx.test.desc.has_z_test())
			return true;

		bool implied_z_mask = ctx.test.desc.ATE != 0 &&
		                      ctx.test.desc.ATST == ATST_NEVER &&
		                      ctx.test.desc.AFAIL != AFAIL_ZB_ONLY;

		// We need to write depth.
		// ZTST_NEVER will trigger degenerate draw and won't hit this path.
		if (!implied_z_mask && ctx.zbuf.desc.ZMSK == 0)
			return true;
	}

	return false;
}

void GSInterface::update_color_feedback_state()
{
	if (!get_and_clear_dirty_flag(STATE_DIRTY_FEEDBACK_BIT))
	{
		// If we're in feedback, we have to recheck state every draw. We expect that anyway
		// since FB will likely have to be flushed every draw ...
		if (render_pass.is_color_feedback || render_pass.is_depth_feedback)
			state_tracker.dirty_flags |= STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_TEX_BIT;
		return;
	}

	Reg64<PRIMBits> &prim = registers.prim;
	ContextState &ctx = rendering_context(prim.desc.CTXT);
	RenderPassState::Instance &inst = render_pass.instances[render_pass.current_instance];

	render_pass.is_color_feedback = false;
	render_pass.is_depth_feedback = false;
	render_pass.is_awkward_color_feedback = false;
	render_pass.is_potential_feedback = false;
	render_pass.is_potential_channel_shuffle = false;

	if (!prim.desc.TME)
		return;

	// Mip-mapping is too weird to deal with.
	if (ctx.tex1.desc.has_mipmap() && !hacks.disable_mipmaps)
		return;

	uint32_t tbp0 = uint32_t(rr5_render_texture_base(ctx.tex0.bits, field_display_width));
	uint32_t tex_psm = uint32_t(ctx.tex0.desc.PSM);

	if (ctx.frame.desc.PSM == tex_psm &&
	    (tex_psm == PSMCT16 || tex_psm == PSMCT16S || tex_psm == PSMZ16 || tex_psm == PSMZ16S))
	{
		render_pass.is_potential_channel_shuffle = true;
	}

	// A game might use REGION_CLAMP to align the effective "base pointer" of the texture to the frame buffer.
	if (!is_palette_format(tex_psm))
	{
		if (ctx.clamp.desc.WMS == CLAMPBits::REGION_CLAMP && ctx.clamp.desc.MINU != 0)
			tbp0 += PGS_BLOCKS_PER_PAGE * (uint32_t(ctx.clamp.desc.MINU) >> get_data_structure(tex_psm).page_width_log2);
		if (ctx.clamp.desc.WMT == CLAMPBits::REGION_CLAMP && ctx.clamp.desc.MINV != 0)
			tbp0 += PGS_BLOCKS_PER_PAGE * uint32_t(ctx.tex0.desc.TBW) * (uint32_t(ctx.clamp.desc.MINV) >> get_data_structure(tex_psm).page_height_log2);
	}

	const bool equal_address_color = tbp0 == ctx.frame.desc.page(vram_size) * PGS_BLOCKS_PER_PAGE;
	// Only consider feedbacks if we're actually Z sensitive, i.e. there is a depth buffer to read in the first place.
	const bool equal_address_depth = tbp0 == ctx.zbuf.desc.page(vram_size) * PGS_BLOCKS_PER_PAGE &&
	                                 (inst.z_sensitive || state_is_z_sensitive());

	if (equal_address_color)
	{
		if (swizzle_compat_key(tex_psm) != swizzle_compat_key(ctx.frame.desc.PSM) ||
		    uint32_t(ctx.tex0.desc.TBW) != ctx.frame.desc.FBW)
		{
			// If we have overlapping address, but the swizzling format is off, this is pure mayhem, and we force-disable caching.
			// It makes zero sense to try anything reasonable here.
			render_pass.is_color_feedback = true;
			render_pass.is_awkward_color_feedback = true;
			return;
		}
	}

	if (equal_address_depth)
	{
		if (swizzle_compat_key(tex_psm) != swizzle_compat_key(ctx.zbuf.desc.PSM | ZBUFBits::PSM_MSB) ||
		    uint32_t(ctx.tex0.desc.TBW) != ctx.frame.desc.FBW)
		{
			// Mayhem. We don't really care unless there is content in the wild that relies on this to work well.
			return;
		}
	}

	if (ctx.clamp.desc.WMS == CLAMPBits::REGION_REPEAT || ctx.clamp.desc.WMT == CLAMPBits::REGION_REPEAT)
	{
		// Anything repeat region is too messy.
		return;
	}

	// Check for potential feedback case.
	if (!equal_address_color && !equal_address_depth)
	{
		// If TBP < FBP we may still have a potential feedback caused by game using randomly large TW/TH
		// and not using REGION_CLAMP properly. E.g. a 1024x1024 texture with 32-bit will cover the entirety of VRAM.
		// The end of a texture may straddle into the frame buffer
		// even if game never intends to actually sample from that region.
		// In this case, there's no reasonable way it will work, so try to clamp the page rect to avoid false hazards.
		// This will break if game actually intended to sample like this, but it seems extremely unlikely in practice.
		// TODO: A more proper solution is to do analysis of UV bb per draw when we're in the "potential feedback" case.

		bool is_potential_color_feedback = false;
		bool is_potential_depth_feedback = false;
		compute_has_potential_feedback(ctx.tex0.desc, ctx.clamp.desc,
		                               ctx.frame.desc, ctx.zbuf.desc,
		                               vram_size / PGS_PAGE_ALIGNMENT_BYTES,
		                               is_potential_color_feedback, is_potential_depth_feedback,
		                               rr5_render_texture_base(ctx.tex0.bits, field_display_width));

		bool existing_z_write = inst.z_write;
		if (existing_z_write)
		{
			// Only accept existing Z writes in the render pass if we keep appending to it,
			// i.e. there are no FB pointer changes. Otherwise, we may falsely consider it a feedback.
			existing_z_write = inst.frame.desc.compat_for_memory(ctx.frame.desc, vram_size) &&
			                   inst.zbuf.desc.compat_for_memory(ctx.zbuf.desc, vram_size);
		}

		// Cannot rely on existing_z_write fully since this is called before we commit Z-state.
		bool has_z_write = existing_z_write || (state_is_z_sensitive() && ctx.zbuf.desc.ZMSK == 0);

		uint32_t tex_write_mask = psm_word_write_mask(tex_psm);
		uint32_t fb_write_mask = psm_word_write_mask(inst.frame.desc.PSM);
		uint32_t z_write_mask = psm_word_write_mask(inst.zbuf.desc.PSM);

		// If aliasing with 8H and 24, that is fine.
		if ((tex_write_mask & fb_write_mask) == 0)
			is_potential_color_feedback = false;
		if ((tex_write_mask & z_write_mask) == 0 || !has_z_write)
			is_potential_depth_feedback = false;

		render_pass.is_potential_feedback = is_potential_color_feedback || is_potential_depth_feedback;

		if (render_pass.is_potential_feedback)
		{
			LocalDataStructure layout = get_data_structure(ctx.tex0.desc.PSM);

			render_pass.potential_feedback.base_page = uint32_t(rr5_render_texture_base(ctx.tex0.bits, field_display_width)) / PGS_BLOCKS_PER_PAGE;
			render_pass.potential_feedback.page_width_log2 = layout.page_width_log2;
			render_pass.potential_feedback.page_height_log2 = layout.page_height_log2;
			render_pass.potential_feedback.page_stride = ctx.tex0.desc.TBW;
			if (ctx.tex0.desc.PSM == PSMT4 || ctx.tex0.desc.PSM == PSMT8)
				render_pass.potential_feedback.page_stride >>= 1;
			// Potential straddle.
			render_pass.potential_feedback.width_bias = (rr5_render_texture_base(ctx.tex0.bits, field_display_width) & (PGS_BLOCKS_PER_PAGE - 1)) != 0 ? 1 : 0;

			uint32_t num_safe_pages = UINT32_MAX;
			if (is_potential_color_feedback)
			{
				uint32_t safe_color_pages = ctx.frame.desc.page(vram_size) - render_pass.potential_feedback.base_page;
				safe_color_pages &= vram_size / PGS_PAGE_ALIGNMENT_BYTES - 1;
				num_safe_pages = std::min<uint32_t>(num_safe_pages, safe_color_pages);
			}

			if (is_potential_depth_feedback)
			{
				uint32_t safe_depth_pages = ctx.zbuf.desc.page(vram_size) - render_pass.potential_feedback.base_page;
				safe_depth_pages &= vram_size / PGS_PAGE_ALIGNMENT_BYTES - 1;
				num_safe_pages = std::min<uint32_t>(num_safe_pages, safe_depth_pages);
			}

			if (render_pass.potential_feedback.width_bias >= num_safe_pages)
				render_pass.is_potential_feedback = false;
			else
				render_pass.potential_feedback.max_safe_page = num_safe_pages - 1u - render_pass.potential_feedback.width_bias;
		}
	}
	else
	{
		// If we're in proper feedback, we have to recheck state every draw, since texture state depends on per-primitive UVs.
		render_pass.is_color_feedback = equal_address_color &&
		                                (psm_word_write_mask(tex_psm) & psm_word_write_mask(ctx.frame.desc.PSM)) != 0;
		render_pass.is_depth_feedback = equal_address_depth &&
		                                (psm_word_write_mask(tex_psm) & psm_word_write_mask(ctx.zbuf.desc.PSM)) != 0;

		state_tracker.dirty_flags |= STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_TEX_BIT;
	}
}

#define PGS_UV_CLAMP(v) ((v) < INT32_MIN / 2 ? INT32_MIN / 2 : (v) > INT32_MAX / 2 ? INT32_MAX / 2 : (v))

template <bool quad, unsigned num_vertices, bool conservative>
static void compute_uv_bb(const VertexAttribute *attr, const ContextState &ctx, const PRIMBits &prim, ivec4 &uv_bb,
                          ivec2 *uvs, bool *needs_perspective)
{
	int width = 1 << int(ctx.tex0.desc.TW);
	int height = 1 << int(ctx.tex0.desc.TH);
	float fwidth = float(width * 16);
	float fheight = float(height * 16);
	ivec2 local_uvs[3];

	if (needs_perspective)
		*needs_perspective = false;
	if (!uvs)
		uvs = local_uvs;

	if (prim.FST)
	{
		uvs[0] = ivec2{ int32_t(attr[0].uv.x), int32_t(attr[0].uv.y) };
		uvs[1] = ivec2{ int32_t(attr[1].uv.x), int32_t(attr[1].uv.y) };
		if (!quad)
			uvs[2] = ivec2{ int32_t(attr[2].uv.x), int32_t(attr[2].uv.y) };
	}
	else
	{
		// If we have perspective, we cannot assume pixel correctness.
		// For sprite, Q is flat, and we only use Q0 anyway.
		if (!quad && needs_perspective)
			if (attr[0].q != attr[1].q || attr[1].q != attr[2].q)
				*needs_perspective = true;

		// No texel bound can be computed from a Q of zero or NaN, so
		// none is claimed. The widest box sends every consumer down its
		// conservative branch -- REGION_CLAMP is not promoted and pixel
		// feedback is refused -- which is the honest answer, and a
		// vertex with a degenerate Q is certainly not the flat-Q 1:1
		// mapping the feedback path is looking for.
		if (!pgs_q_is_usable(attr[0].q) || !pgs_q_is_usable(attr[1].q) ||
		    (!quad && !pgs_q_is_usable(attr[2].q)))
		{
			if (needs_perspective)
				*needs_perspective = true;
			uv_bb = ivec4{ INT32_MIN / 2, INT32_MIN / 2, INT32_MAX / 2, INT32_MAX / 2 };
			return;
		}

		// A usable Q still leaves S/Q free to land past what an int32
		// holds, so the conversions saturate, and then clamp to the range
		// the widest box above uses: what is added to them and taken from
		// them below stays inside an int32.
		float inv_q0 = 1.0f / attr[0].q;
		float inv_q1 = 1.0f / attr[1].q;
		uvs[0] = ivec2{ pgs_f32_to_i32_sat(fwidth * (attr[0].st.x * inv_q0)),
		                pgs_f32_to_i32_sat(fheight * (attr[0].st.y * inv_q0)) };
		uvs[1] = ivec2{ pgs_f32_to_i32_sat(fwidth * (attr[1].st.x * inv_q1)),
		                pgs_f32_to_i32_sat(fheight * (attr[1].st.y * inv_q1)) };

		if (!quad)
		{
			float inv_q2 = 1.0f / attr[2].q;
			uvs[2] = ivec2{ pgs_f32_to_i32_sat(fwidth * (attr[2].st.x * inv_q2)),
			                pgs_f32_to_i32_sat(fheight * (attr[2].st.y * inv_q2)) };
		}

		for (unsigned k = 0; k < (quad ? 2u : 3u); k++)
		{
			uvs[k].x = PGS_UV_CLAMP(uvs[k].x);
			uvs[k].y = PGS_UV_CLAMP(uvs[k].y);
		}
	}

	ivec2 uv_min, uv_max;
	pgs_pair_min2(&uvs[0], &uvs[1], &uv_min);
	pgs_pair_max2(&uvs[0], &uvs[1], &uv_max);
	if (!quad)
	{
		pgs_pair_min2(&uv_min, &uvs[2], &uv_min);
		pgs_pair_max2(&uv_max, &uvs[2], &uv_max);
	}

	if (conservative)
	{
		if (ctx.tex1.desc.MMAG != 0)
		{
			// Consider linear filtering if using that. Expand the BB appropriately.
			uv_min.x -= 1 << (PGS_SUBPIXEL_BITS - 1);
			uv_min.y -= 1 << (PGS_SUBPIXEL_BITS - 1);
			uv_max.x += (1 << (PGS_SUBPIXEL_BITS - 1)) - 1;
			uv_max.y += (1 << (PGS_SUBPIXEL_BITS - 1)) - 1;
		}
		else if (!prim.FST)
		{
			// Consider FP rounding errors.
			uv_min.x -= 1; uv_min.y -= 1;
			uv_max.x += 1; uv_max.y += 1;
		}
	}

	// This can safely become a REGION_CLAMP.
	uv_bb = ivec4{ uv_min.x >> PGS_SUBPIXEL_BITS, uv_min.y >> PGS_SUBPIXEL_BITS,
	               uv_max.x >> PGS_SUBPIXEL_BITS, uv_max.y >> PGS_SUBPIXEL_BITS };

	if (!conservative)
	{
		// The bottom-right pixels tend to be unused due to raster rules.
		// If there's only a one pixel overlap region, we can safely ignore that since
		// it's going to be a false positive in 99.999999% of cases ...
		uv_bb.z = std::max<int>(uv_bb.z - 1, 0);
		uv_bb.w = std::max<int>(uv_bb.w - 1, 0);
	}
}

template <bool quad, unsigned num_vertices>
GSInterface::FBFeedbackMode
GSInterface::deduce_color_feedback_mode(const VertexPosition *pos, const VertexAttribute *attr,
                                        const ContextState &ctx, const PRIMBits &prim,
                                        ivec4 &uv_bb, const ivec4 &bb)
{
	// Sprite and triangle is fine. Line is not ok.
	constexpr bool can_feedback = num_vertices == 3 || (quad && num_vertices == 2);
	if (!can_feedback)
		return FBFeedbackMode::None;

	if (render_pass.is_awkward_color_feedback)
		return FBFeedbackMode::BypassHazards;

	int width = 1 << int(ctx.tex0.desc.TW);
	int height = 1 << int(ctx.tex0.desc.TH);
	bool needs_perspective = false;

	ivec2 uvs[3] = {};
	compute_uv_bb<quad, num_vertices, true>(attr, ctx, prim, uv_bb, uvs, &needs_perspective);

	// Check if we're sampling outside the texture's range. In this case we get clamp or repeat,
	// and we cannot assume 1:1 pixel mapping.
	// We'll allow equal, since bottom-right pixels won't get rendered usually.
	// Any line with linear filtering is probably not pixel feedback.
	// Anything with perspective won't work with Pixel mode either.
	if (needs_perspective)
		return FBFeedbackMode::Sliced;

	// Based on the primitive BB, if the region clamp contains the full primitive BB, we cannot observe clamping,
	// so ignore the effect.
	if (uint32_t(ctx.clamp.desc.WMS) == CLAMPBits::REGION_CLAMP)
	{
		int minu = int(ctx.clamp.desc.MINU);
		int maxu = int(ctx.clamp.desc.MAXU);
		if (bb.x < minu || bb.z > maxu)
			return FBFeedbackMode::Sliced;
	}
	else if (bb.z >= width)
		return FBFeedbackMode::Sliced;

	if (uint32_t(ctx.clamp.desc.WMT) == CLAMPBits::REGION_CLAMP)
	{
		int minv = int(ctx.clamp.desc.MINV);
		int maxv = int(ctx.clamp.desc.MAXV);
		if (bb.y < minv || bb.w > maxv)
			return FBFeedbackMode::Sliced;
	}
	else if (bb.w >= height)
		return FBFeedbackMode::Sliced;

	ivec2 uv0_delta = { uvs[0].x - pos[0].pos.x, uvs[0].y - pos[0].pos.y };
	ivec2 uv1_delta = { uvs[1].x - pos[1].pos.x, uvs[1].y - pos[1].pos.y };
	ivec2 min_delta, max_delta;
	pgs_pair_min2(&uv0_delta, &uv1_delta, &min_delta);
	pgs_pair_max2(&uv0_delta, &uv1_delta, &max_delta);

	if (!quad)
	{
		ivec2 uv2_delta = { uvs[2].x - pos[2].pos.x, uvs[2].y - pos[2].pos.y };
		pgs_pair_min2(&min_delta, &uv2_delta, &min_delta);
		pgs_pair_max2(&max_delta, &uv2_delta, &max_delta);
	}

	int min_delta2 = std::min(min_delta.x, min_delta.y);
	int max_delta2 = std::max(max_delta.x, max_delta.y);

	if (ctx.tex1.desc.MMAG == TEX1Bits::LINEAR)
	{
		// Must land on pixel center for LINEAR to work.
		if (min_delta2 != (1 << (PGS_SUBPIXEL_BITS - 1)) || max_delta2 != (1 << (PGS_SUBPIXEL_BITS - 1)))
			return FBFeedbackMode::Sliced;
	}
	else
	{
		// The UV offset must be in range of [0, 2^SUBPIXEL_BITS - 1]. This guarantees snapping with NEAREST.
		// 8 is ideal. That means pixel centers during interpolation will land exactly in the center of the texel.
		if (min_delta2 < 0 || max_delta2 >= (1 << PGS_SUBPIXEL_BITS))
			return FBFeedbackMode::Sliced;
	}

	// Perf go brrrrrrr.
	return FBFeedbackMode::Pixel;
}

/* Offscreen effects read the same Z image at its native pitch and raster.
 * Their original Z24 view shares the high-byte texture atlas, so the GPU
 * copy preserves that byte. Main geometry retains the expanded backing. */
void GSInterface::restore_rr5_wrapped_depth()
{
	if (!field_depth_spilled)
		return;
	PageRect destination = {};
	destination.page_width = 28;
	destination.page_height = 1;
	destination.block_mask = destination.write_mask = UINT32_MAX;
	tracker.mark_transfer_write(destination);
	tracker.invalidate_texture_cache(render_pass.clut_instance);
	renderer.copy_rr5_wrapped_depth(0);
	field_depth_spilled = false;
	field_mirror_epoch[0] = UINT64_MAX;
}void GSInterface::prepare_rr5_native_depth(unsigned force)
{
	const ContextState &guest = registers.ctx[registers.prim.desc.CTXT];
	if ((!force && (rr5_render_main(guest.frame.bits) || rr5_render_depth_target(guest.frame.bits) ||
		((unsigned)guest.zbuf.bits & 511u) != 140)) ||
		field_native_depth_epoch == field_depth_epoch)
		return;
	PageRect source = {}, destination = {};
	source.base_page = 512u + 2u * rr5_render_pages(field_display_width);
	source.page_width = rr5_render_pages(field_display_width);
	source.page_height = 1;
	source.block_mask = source.write_mask = UINT32_MAX;
	destination.base_page = 140;
	destination.page_width = 70;
	destination.page_height = 1;
	destination.block_mask = UINT32_MAX;
	destination.write_mask = 0x00ffffffu;
	(void)tracker.mark_transfer_copy(destination, source);
	tracker.invalidate_texture_cache(render_pass.clut_instance);
	renderer.materialize_rr5_native_view(source.base_page, 140, field_display_width, field_display_mode);
	field_native_depth_epoch = field_depth_epoch;
}
extern "C" float lrps2_rrv_backdrop_columns(void);
extern "C" int lrps2_rrv_backdrop_pal(void);

struct RR5BackdropVertex
{
	VertexPosition pos;
	VertexAttribute attr;
};



static RR5BackdropVertex rr5_backdrop_mix(const RR5BackdropVertex &a, const RR5BackdropVertex &b, float f)
{
	RR5BackdropVertex out = a;
	out.pos.pos.x = int(a.pos.pos.x + (b.pos.pos.x - a.pos.pos.x) * f + 0.5f);
	out.pos.pos.y = int(a.pos.pos.y + (b.pos.pos.y - a.pos.pos.y) * f + 0.5f);
	out.pos.z = uint32_t(double(a.pos.z) + (double(b.pos.z) - a.pos.z) * f);
	out.attr.q = a.attr.q + (b.attr.q - a.attr.q) * f;
	out.attr.st.x = a.attr.st.x + (b.attr.st.x - a.attr.st.x) * f;
	out.attr.st.y = a.attr.st.y + (b.attr.st.y - a.attr.st.y) * f;
	out.attr.rgba = 0;
	for (unsigned shift = 0; shift < 32; shift += 8)
	{
		float ac = (a.attr.rgba >> shift) & 255;
		float bc = (b.attr.rgba >> shift) & 255;
		out.attr.rgba |= uint32_t(ac + (bc - ac) * f + 0.5f) << shift;
	}
	return out;
}

template <bool list_primitive, bool fan_primitive, bool quad, unsigned num_vertices>
void GSInterface::drawing_kick_append(const VertexPosition *derived_pos, const VertexAttribute *derived_attr)
{
	Reg64<PRIMBits> &prim = registers.prim;
	if (field_display_width)
	{
		const ContextState &guest = registers.ctx[prim.desc.CTXT];
		if (field_depth_spilled && (rr5_render_depth_target(guest.frame.bits) ||
			(rr5_render_main(guest.frame.bits) && guest.test.desc.ZTE &&
			(!guest.zbuf.desc.ZMSK || guest.test.desc.has_z_test()))))
			restore_rr5_wrapped_depth();
		prepare_rr5_native_depth(0);
	}
	ContextState &ctx = rendering_context(prim.desc.CTXT);

	VertexAttribute attr[3];
	VertexPosition pos[3];
	uint64_t saved_clamp = ctx.clamp.bits;
	uint64_t saved_tex1 = ctx.tex1.bits;
	unsigned atlas_changed = 0;
	const bool field_point = field_display_width && num_vertices == 1 &&
		!prim.desc.TME && rr5_render_main(registers.ctx[prim.desc.CTXT].frame.bits);

	if (num_vertices == 1)
	{
		pos[0] = vertex_queue.pos[vertex_queue.slot(vertex_queue.count - 1)];
		attr[0] = vertex_queue.attr[vertex_queue.slot(vertex_queue.count - 1)];

		if (field_point)
		{
			pos[0].pos.x &= ~((1 << PGS_SUBPIXEL_BITS) - 1);
			pos[0].pos.y &= ~((1 << PGS_SUBPIXEL_BITS) - 1);
		}
		else
		{
			// According to TJnotJT: half pixel points round up.
			// Make use of top-left rules here to contruct a primitive
			// which has bottom-right wins rules.
			pos[0].pos.x -= (1 << (PGS_SUBPIXEL_BITS - 1)) - 1;
			pos[0].pos.y -= (1 << (PGS_SUBPIXEL_BITS - 1)) - 1;
		}

		pos[1] = pos[0];
		attr[1] = attr[0];
		pos[1].pos.x += 1 << PGS_SUBPIXEL_BITS;
		pos[1].pos.y += 1 << PGS_SUBPIXEL_BITS;
	}
	else if (num_vertices == 2)
	{
		for (uint32_t i = 0; i < num_vertices; i++)
		{
			pos[i] = vertex_queue.pos[vertex_queue.slot(vertex_queue.count - 1 - i)];
			attr[i] = vertex_queue.attr[vertex_queue.slot(vertex_queue.count - 1 - i)];
		}
	}
	else if (num_vertices == 3)
	{
		for (uint32_t i = 0; i < num_vertices; i++)
		{
			pos[i] = vertex_queue.pos[vertex_queue.slot(2 - i)];
			attr[i] = vertex_queue.attr[vertex_queue.slot(2 - i)];
		}
	}

	if ((num_vertices == 2 || num_vertices == 3) && derived_pos)
	{
		for (unsigned i = 0; i < num_vertices; i++)
		{
			pos[i] = derived_pos[i];
			attr[i] = derived_attr[i];
		}
	}
	else if (num_vertices == 3 && field_display_width && prim.bits == 0x25c &&
		registers.ctx[prim.desc.CTXT].tex0.bits == UINT64_C(0x2006840621413380) &&
		lrps2_rrv_backdrop_columns() > 6.0f)
	{
		const float columns = lrps2_rrv_backdrop_columns();
		const bool pal = lrps2_rrv_backdrop_pal();
		const unsigned span = pal ? 6 : (columns < 8.0f ? 7 : 8);
		const float scale = pal ? 1.0f : columns / 6.0f;
		const int boundaries[] = {-119, 2411, 4570, 6435, 8062, 9494, 10764, 11898, 12918};
		RR5BackdropVertex input[3];
		float min_phase = 100.0f, max_phase = -100.0f;
		for (unsigned i = 0; i < 3; i++)
		{
			input[i] = {pos[i], attr[i]};
			const float x = 5120.0f + (pos[i].pos.x - 5120.0f) * scale;
			unsigned column = 0;
			while (column + 1 < span && x >= boundaries[column + 1])
				column++;
			const float cell = column + (x - boundaries[column]) / (boundaries[column + 1] - boundaries[column]);
			const float phase = cell * columns / span;
			input[i].attr.st.y = phase * input[i].attr.q;
			input[i].pos.pos.x = -119 + int(10883 * (x - boundaries[0]) / (boundaries[span] - boundaries[0]) + 0.5f);
			min_phase = std::min(min_phase, phase);
			max_phase = std::max(max_phase, phase);
		}
		for (int tile = std::max(0, int(min_phase)); tile < columns && tile <= max_phase; tile++)
		{
			RR5BackdropVertex polygon[6], temp[6];
			unsigned length = 3;
			memcpy(polygon, input, sizeof(input));
			for (int side = 0; side < 2 && length; side++)
			{
				unsigned out_count = 0;
				for (unsigned i = 0; i < length; i++)
				{
					const RR5BackdropVertex &a = polygon[i], &b = polygon[(i + 1) % length];
					const float da = a.attr.st.y - (tile + side) * a.attr.q;
					const float db = b.attr.st.y - (tile + side) * b.attr.q;
					const bool inside_a = side ? da <= 0.0f : da >= 0.0f;
					const bool inside_b = side ? db <= 0.0f : db >= 0.0f;
					if (inside_a)
						temp[out_count++] = a;
					if (inside_a != inside_b)
						temp[out_count++] = rr5_backdrop_mix(a, b, da / (da - db));
				}
				length = out_count;
				memcpy(polygon, temp, length * sizeof(*polygon));
			}
			for (unsigned i = 0; i < length; i++)
				polygon[i].attr.st.y = 0.6f * (polygon[i].attr.st.y - tile * polygon[i].attr.q);
			for (unsigned i = 1; i + 1 < length; i++)
			{
				const VertexPosition vertices[] = {polygon[0].pos, polygon[i].pos, polygon[i + 1].pos};
				const int64_t ax = vertices[1].pos.x - vertices[0].pos.x;
				const int64_t ay = vertices[1].pos.y - vertices[0].pos.y;
				const int64_t bx = vertices[2].pos.x - vertices[0].pos.x;
				const int64_t by = vertices[2].pos.y - vertices[0].pos.y;
				if (ax * by == ay * bx)
					continue;
				const VertexAttribute attributes[] = {polygon[0].attr, polygon[i].attr, polygon[i + 1].attr};
				drawing_kick_append<list_primitive, fan_primitive, quad, num_vertices>(vertices, attributes);
			}
		}
		return;
	}

 if (field_display_width && !quad && num_vertices == 2 && !derived_pos &&
  prim.bits == 0x24a && rr5_render_main(registers.ctx[prim.desc.CTXT].frame.bits) &&
  registers.ctx[prim.desc.CTXT].scissor.bits == UINT64_C(0xdf0000027f0000) &&
  rr5_render_field_line_alpha(registers.ctx[prim.desc.CTXT].alpha.bits) &&
  attr[0].rgba == attr[1].rgba && rr5_render_field_line_segment(
   pos[0].pos.x, pos[0].pos.y, pos[1].pos.x, pos[1].pos.y, attr[0].rgba))
  return;
 int qualify_shift = 0, qualify_y = 0;
 if (field_display_width && num_vertices == 2 && !derived_pos &&
  rr5_render_main(registers.ctx[prim.desc.CTXT].frame.bits))
 {
  int a = pos[0].pos.x < pos[1].pos.x ? 0 : 1;
  int b = a ^ 1;
  int span = rr5_render_qualify_piece(registers.ctx[prim.desc.CTXT].tex0.bits,
   unsigned(prim.bits), pos[a].pos.x, pos[a].pos.y, pos[b].pos.x, pos[b].pos.y,
   attr[a].uv.x, attr[a].uv.y, attr[b].uv.x, attr[b].uv.y);
  if (span) qualify_shift = rr5_render_qualify_shift(span, pos[b].pos.x - pos[a].pos.x,
   6.0f / lrps2_rrv_backdrop_columns());
  qualify_y = rr5_render_qualify_panel_offset(span);
 }
	if (field_display_width && quad && num_vertices == 2 && !derived_pos &&
		rr5_render_main(registers.ctx[prim.desc.CTXT].frame.bits))
	{
		rr5_button_shape shape;
		if (rr5_render_button_mask(registers.ctx[prim.desc.CTXT].tex0.bits,
			registers.ctx[prim.desc.CTXT].tex1.bits, prim.bits, registers.ctx[prim.desc.CTXT].test.bits,
			registers.ctx[prim.desc.CTXT].alpha.bits, attr[0].uv.x, attr[0].uv.y, attr[1].uv.x, attr[1].uv.y) &&
			rr5_render_button_shape(pos[0].pos.x, pos[0].pos.y, pos[1].pos.x, pos[1].pos.y,
				attr[0].uv.x, attr[1].uv.x, &shape))
		{
			unsigned row;
			for (row = 0; row <= 2 * shape.ry; row++)
			{
				int xy[4];
				unsigned uv[2];
				VertexPosition band_pos[2];
				VertexAttribute band_attr[2];
				band_pos[0] = band_pos[1] = pos[0];
				band_attr[0] = band_attr[1] = attr[0];
				rr5_render_button_piece(&shape, row, xy, uv);
				band_pos[0].pos.x = xy[0]; band_pos[0].pos.y = xy[1];
				band_pos[1].pos.x = xy[2]; band_pos[1].pos.y = xy[3];
				band_attr[0].uv.x = band_attr[1].uv.x = uv[0];
				band_attr[0].uv.y = band_attr[1].uv.y = uv[1];
				drawing_kick_append<list_primitive, fan_primitive, quad, num_vertices>(band_pos, band_attr);
				post_draw_kick_handler();
			}
			return;
		}
	}
	if (field_display_width && quad && num_vertices == 2 && !derived_pos && prim.desc.TME && prim.desc.FST &&
		rr5_render_main(registers.ctx[prim.desc.CTXT].frame.bits) &&
		rr5_render_indexed(unsigned(ctx.tex0.desc.PSM)) &&
		(ctx.clamp.bits & 3u) <= 1 && ((ctx.clamp.bits >> 2) & 3u) <= 1)
	{
		unsigned x0, x1, y0, y1, vertex;
		if ((registers.ctx[prim.desc.CTXT].tex1.bits & 0x1e0u) == 0)
		{
			for (vertex = 0; vertex < 2; vertex++)
			{
				attr[vertex].uv.x = rr5_render_sprite_uv_end(pos[vertex ^ 1u].pos.x, pos[vertex].pos.x,
					attr[vertex ^ 1u].uv.x, attr[vertex].uv.x, 1);
				attr[vertex].uv.y = rr5_render_sprite_uv_end(pos[vertex ^ 1u].pos.y, pos[vertex].pos.y,
					attr[vertex ^ 1u].uv.y, attr[vertex].uv.y, 2);
			}
		}
		const uint64_t native_scissor = registers.ctx[prim.desc.CTXT].scissor.bits;
		bool linear = ctx.tex1.desc.MMAG == TEX1Bits::LINEAR;
		if (rr5_render_sprite_axis_clipped(pos[0].pos.x, pos[1].pos.x, attr[0].uv.x, attr[1].uv.x,
			1u << unsigned(ctx.tex0.desc.TW), linear, unsigned(native_scissor & 2047u),
			unsigned((native_scissor >> 16) & 2047u), &x0, &x1) &&
			rr5_render_sprite_axis_clipped(pos[0].pos.y, pos[1].pos.y, attr[0].uv.y, attr[1].uv.y,
			1u << unsigned(ctx.tex0.desc.TH), linear, unsigned((native_scissor >> 32) & 2047u),
			unsigned((native_scissor >> 48) & 2047u), &y0, &y1))
		{
			ctx.clamp.bits = rr5_render_sprite_clamp(saved_clamp, x0, x1, y0, y1);
			atlas_changed = 1;
			state_tracker.dirty_flags |= STATE_DIRTY_TEX_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_FEEDBACK_BIT;
		}
	}


	if (field_display_width && quad && num_vertices == 2 &&
		rr5_render_aux_min_filter(registers.ctx[prim.desc.CTXT].tex0.bits,
			registers.ctx[prim.desc.CTXT].tex1.bits, registers.ctx[prim.desc.CTXT].frame.bits,
			prim.bits, pos[0].pos.x, pos[0].pos.y, pos[1].pos.x, pos[1].pos.y,
			attr[0].uv.x, attr[0].uv.y, attr[1].uv.x, attr[1].uv.y))
	{
		ctx.tex1.bits |= (uint64_t)1 << 5;
		atlas_changed |= 2;
		state_tracker.dirty_flags |= STATE_DIRTY_TEX_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_FEEDBACK_BIT;
	}
	/* Horizontal one-pixel menu bands must cover the enlarged raster,
	 * rather than retaining a one-output-pixel line width. */
	bool field_line = field_display_width && !quad && num_vertices == 2 &&
		!prim.desc.TME && !prim.desc.AA1 &&
		rr5_render_main(registers.ctx[prim.desc.CTXT].frame.bits) &&
		pos[0].pos.y == pos[1].pos.y && attr[0].rgba == attr[1].rgba &&
		std::min(pos[0].pos.x, pos[1].pos.x) == 0 &&
		std::max(pos[0].pos.x, pos[1].pos.x) == 640 * 16;
	if (field_line)
	{
		pos[0].pos.x = 0;
		pos[1].pos.x = 640 * 16;
		pos[1].pos.y += 16;
	}
	/* Keep queued vertices native: strips may reuse them after FRAME or
	 * TEX0 changes. Derive all vertices with the primitive's current state. */
	if (field_display_width)
	{
		const float foreground_scale = rr5_render_silhouette_copy(registers.ctx[prim.desc.CTXT].frame.bits,
			registers.ctx[prim.desc.CTXT].tex0.bits, prim.bits, registers.ctx[prim.desc.CTXT].test.bits,
			registers.ctx[prim.desc.CTXT].alpha.bits) ? 6.0f / lrps2_rrv_backdrop_columns() : 1.0f;
		uint32_t count = (quad || field_point) ? 2 : num_vertices;
		for (uint32_t i = 0; i < count; i++)
		{
			pos[i].pos.x -= qualify_shift;
			pos[i].pos.y += qualify_y;
			if (foreground_scale != 1.0f)
				pos[i].pos.x = rr5_render_foreground_x(pos[i].pos.x, foreground_scale);
			finish_field_vertex(pos[i], attr[i]);
		}
	}

	// Take into account line expansion just to be safe.
	const bool is_line = !quad && num_vertices == 2 && !field_line;

	ivec2 lo_pos, hi_pos;
	pgs_pair_min_max3(&pos[0].pos, &pos[1].pos, &pos[2].pos,
	                  num_vertices == 3 ? 1 : 0, &lo_pos, &hi_pos);

	ivec2 pre_snap_lo = lo_pos;
	ivec2 pre_snap_hi = hi_pos;

	hi_pos.x -= 1; hi_pos.y -= 1;
	// Tighten the bounding box according to top-left raster rules.
	if (!render_pass.field_aware_rendering)
	{
		const int32_t snap = (1 << int(PGS_SUBPIXEL_BITS - sampling_rate_y_log2)) - 1;
		lo_pos.x += snap; lo_pos.y += snap;
	}

	lo_pos.x >>= int(PGS_SUBPIXEL_BITS); lo_pos.y >>= int(PGS_SUBPIXEL_BITS);
	hi_pos.x >>= int(PGS_SUBPIXEL_BITS); hi_pos.y >>= int(PGS_SUBPIXEL_BITS);

	// We implement lines as a parallelogram which expand X or Y by +/- 0.5
	// pixel or 1.0 pixel depending on AA1 mode.
	// Triangle AA1 is very similar to line AA since it's modelled as line AA on edges,
	// creating some kind of "feathered" rasterization.
	if (is_line || registers.prim.desc.enables_aa1())
	{
		lo_pos.x -= 1; lo_pos.y -= 1;
		hi_pos.x += 1; hi_pos.y += 1;
	}

	if (get_and_clear_dirty_flag(STATE_DIRTY_SCISSOR_BIT))
	{
		ivec2 sci_lo = { int32_t(ctx.scissor.desc.SCAX0), int32_t(ctx.scissor.desc.SCAY0) };
		ivec2 sci_hi = { int32_t(ctx.scissor.desc.SCAX1), int32_t(ctx.scissor.desc.SCAY1) };
		// This is somewhat dubious, but there's no logical reason to render outside one page's worth of width
		// when using FBW = 0 for whatever reason. Duplicating page writes would wreak havoc.
		render_pass.scissor_lo = sci_lo;
		render_pass.scissor_hi = sci_hi;
		int fbw_deduced_width = std::max<int>(1, int(ctx.frame.desc.FBW)) * PGS_BUFFER_WIDTH_SCALE;
		render_pass.scissor_hi_x_fb = std::min<int>(sci_hi.x, fbw_deduced_width - 1);
		render_pass.can_fb_wraparound = ctx.frame.desc.FBW != 0 && render_pass.scissor_hi_x_fb < render_pass.scissor_hi.x;
	}

	pgs_pair_clamp(&render_pass.scissor_lo, &render_pass.scissor_hi, &lo_pos, &hi_pos);
	ivec4 bb = { lo_pos.x, lo_pos.y, hi_pos.x, hi_pos.y };

	// Check for degenerate BB. Can happen if primitive is clipped away completely by scissor.
	if (bb.z < bb.x || bb.w < bb.y)
	{
		rr5_render_restore_texture_state(&ctx.clamp.bits, saved_clamp, &ctx.tex1.bits, saved_tex1, &state_tracker.dirty_flags, STATE_DIRTY_TEX_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_FEEDBACK_BIT, atlas_changed);
		return;
	}

	bool is_parallelogram_candidate = false;
	if (num_vertices == 3)
	{
		// If two adjacent triangles look a lot like a sprite we can fuse the two triangles into a quad,
		// which is more efficient for our renderer.
		// Also, skip any hazard checking when doing this.
		// This helps avoid a lot of false positives when doing feedback rendering with two triangles which form a quad.
		// Also speeds up raster / binning since we only have to consider one primitive.

		PrimOrder order;
		is_parallelogram_candidate = triangle_is_parallelogram_candidate(
				pos, attr, &pre_snap_lo.x, &pre_snap_hi.x, prim.desc, order);

		// If no state changed, try to match the parallelogram.
		if (state_tracker.dirty_flags == 0 && is_parallelogram_candidate &&
		    render_pass.last_triangle_is_parallelogram_candidate &&
		    triangles_form_parallelogram(pos, attr, order,
		                                 render_pass.positions + (render_pass.primitive_count - 1) * 3,
		                                 render_pass.attributes + (render_pass.primitive_count - 1) * 3,
		                                 render_pass.last_triangle_parallelogram_order,
		                                 prim.desc))
		{
			uint32_t &state = render_pass.prim[render_pass.primitive_count - 1].state;
			state |= (1u << STATE_BIT_PARALLELOGRAM) |
			         (render_pass.last_triangle_parallelogram_order.x << STATE_PARALLELOGRAM_PROVOKING_OFFSET);

			render_pass.last_triangle_is_parallelogram_candidate = false;
			rr5_render_restore_texture_state(&ctx.clamp.bits, saved_clamp, &ctx.tex1.bits, saved_tex1, &state_tracker.dirty_flags, STATE_DIRTY_TEX_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_FEEDBACK_BIT, atlas_changed);
			return;
		}

		render_pass.last_triangle_parallelogram_order = order;
	}

	update_color_feedback_state();
	GSInterface::FBFeedbackMode feedback_mode = FBFeedbackMode::None;
	ivec4 uv_bb = {};
	if (render_pass.is_color_feedback || render_pass.is_depth_feedback)
	{
		// Some heuristics would like to know about this.
		render_pass.last_triangle_is_parallelogram_candidate = is_parallelogram_candidate;
		feedback_mode = deduce_color_feedback_mode<quad, num_vertices>(pos, attr, ctx, prim.desc, uv_bb, bb);
	}
	else if (render_pass.is_potential_feedback || (render_pass.is_potential_channel_shuffle && quad))
		compute_uv_bb<quad, num_vertices, false>(attr, ctx, prim.desc, uv_bb, nullptr, nullptr);

	render_pass.current_primitive_is_channel_shuffle = false;
	if (quad && render_pass.is_potential_channel_shuffle)
	{
		// Channel shuffles are special PS2 hacks that abuse the swizzle layout of 16-bit formats.
		// X coordinate [0, 8) and [8, 15) map to each halve of a 32-bit color word.
		// This can be used to copy R/G into B/A or vice versa.
		// If we detect this case, assume it's not a real feedback.
		// If we don't detect this, it's 20+ RPs per shuffle, which is brutal.
		// If all pixels land within the same 8-pixel column, this is a clear channel shuffle case.
		// Also sanity check that uv_bb is horizontally XOR 8 pixels to be even more safe.
		if ((bb.x & ~7) == (bb.z & ~7) && (uv_bb.x ^ 8) == bb.x && uv_bb.y == bb.y)
			render_pass.current_primitive_is_channel_shuffle = true;
	}

	// If there's a partial transfer in-flight, flush it.
	// The write should technically happen as soon as we write HWREG.
	// This can trigger a texture invalidation. We need to do it here, before checking for texture dirty state.
	if (prim.desc.TME && transfer_state.host_to_local_active &&
	    transfer_payload_qwords() > transfer_state.last_flushed_qwords)
	{
		flush_pending_transfer(true);
	}

	// Even if no state changes, we have to consider potential hazards.
	// If a hazard does occur, dirty bits will be set appropriately,
	// re-triggering state checks.
	check_frame_buffer_state();

	if (prim.desc.TME && (state_tracker.dirty_flags & STATE_DIRTY_TEX_BIT) == 0)
	{
		// TEXFLUSH while keeping the texture state frozen is curious.
		if (state_tracker.texflush_counter_pending)
		{
			state_tracker.texflush_counter++;
			state_tracker.texflush_counter_pending = false;
		}

		// Have to make sure it's still safe to read the texture we're using.
		// Only do this when dirty flag is not set. Otherwise, we'll check it when resolving texture index anyway.
		if (state_tracker.texflush_counter != state_tracker.last_texture_index_valid_at_texflush ||
		    feedback_mode != FBFeedbackMode::None)
		{
			if (render_pass.is_potential_feedback)
				texture_page_rects_read_region(uv_bb);
			else
				texture_page_rects_read_full();

			if ((state_tracker.dirty_flags & STATE_DIRTY_TEX_BIT) == 0)
				state_tracker.last_texture_index_valid_at_texflush = state_tracker.texflush_counter;
		}
	}

	drawing_kick_update_state(feedback_mode, uv_bb, bb);

	GSInterface::RenderPassState::Instance &fb_instance = render_pass.instances[render_pass.current_instance];

	PrimitiveAttribute prim_attr;
	memcpy(&prim_attr, &state_tracker.prim_attr_base, sizeof(prim_attr));

	if (quad || field_line || field_point)
	{
		prim_attr.state |= 1u << STATE_BIT_PARALLELOGRAM;
		prim_attr.state |= 1u << STATE_BIT_SPRITE;
		prim_attr.state |= 1u << STATE_BIT_SNAP_RASTER;
		prim_attr.state |= 1u << STATE_BIT_SNAP_ATTRIBUTE;
		prim_attr.state &= ~(1u << STATE_BIT_MULTISAMPLE);
	}
	else if (is_line)
	{
		prim_attr.state |= 1u << STATE_BIT_PARALLELOGRAM;
		prim_attr.state |= 1u << STATE_BIT_LINE;
		// Lines always have less than full coverage, if using AA1, never write Z.
		if ((prim_attr.state & (1u << STATE_BIT_MULTISAMPLE)) != 0)
			prim_attr.state &= ~(1u << STATE_BIT_Z_WRITE);
	}

	if (num_vertices == 1)
	{
		// Don't interpolate anything.
		prim_attr.state |= 1u << STATE_BIT_FIX;
		// Don't think we can reasonably upscale a point. Games can rely on the rounding to generate an exact pixel.
		prim_attr.state |= 1u << STATE_BIT_SNAP_RASTER;
		prim_attr.state |= 1u << STATE_BIT_SNAP_ATTRIBUTE;
	}

	prim_attr.state |= render_pass.current_instance << STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET;

	// If our damage region expands, then mark hazards.
	// This avoids spam where we have to remark pages as dirty every single draw.
	bool rp_expands = false;
	bool is_z_sensitive = state_is_z_sensitive();

	// We go from no Z pages to at least read-only Z.
	if (!fb_instance.z_sensitive && is_z_sensitive)
	{
		fb_instance.z_sensitive = true;
		rp_expands = true;
	}

	// We go from read-only Z to read-write Z.
	if (is_z_sensitive && ctx.zbuf.desc.ZMSK == 0 && !fb_instance.z_write)
	{
		fb_instance.z_write = true;
		// With Z writes existing, we might have a feedback we didn't have before.
		state_tracker.dirty_flags |= STATE_DIRTY_FEEDBACK_BIT;
		rp_expands = true;
	}

	// Color write mask increases, redamage all pages.
	uint32_t write_mask = ~ctx.frame.desc.FBMSK;
	if ((write_mask & fb_instance.color_write_mask) != write_mask)
	{
		fb_instance.color_write_mask |= write_mask;
		rp_expands = true;
	}

	ivec4 &current_bb = fb_instance.bb;

	if (render_pass.can_fb_wraparound && bb.x > render_pass.scissor_hi_x_fb)
	{
		// Esoteric edge case where a game is attempting to render beyond the width of the frame buffer.
		// What would happen in this case is a wraparound effect where it appears
		// as-if the primitives render on the next page in Y direction instead.
		// The simplest possible fix is to just fix-up the coordinates here.
		// This isn't technically correct in scenarios where there is partial wraparound on the framebuffer's edge,
		// but that would lead to absolute nonsense outcomes and there are no known cases of that happening.

		// Shift the primitive in place, and hope for the best.
		int x_offset = -int(ctx.frame.desc.FBW << fb_instance.fb_page_width_log2);
		int y_offset = int(1u << fb_instance.fb_page_height_log2);

		// It's overwhelmingly likely to resolve in one iteration,
		// so don't bother trying to be cute with integer divisions.
		while (bb.x > render_pass.scissor_hi_x_fb)
		{
			bb.x += x_offset;
			bb.y += y_offset;
			bb.z += x_offset;
			bb.w += y_offset;

			for (uint32_t i = 0; i < num_vertices; i++)
			{
				pos[i].pos.x += x_offset * (1 << PGS_SUBPIXEL_BITS);
				pos[i].pos.y += y_offset * (1 << PGS_SUBPIXEL_BITS);
			}
		}

		bb.z = std::min<int>(bb.z, render_pass.scissor_hi_x_fb);
		bb.x = std::max<int>(bb.x, 0);

		if (bb.z < bb.x)
		{
			rr5_render_restore_texture_state(&ctx.clamp.bits, saved_clamp, &ctx.tex1.bits, saved_tex1, &state_tracker.dirty_flags, STATE_DIRTY_TEX_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_FEEDBACK_BIT, atlas_changed);
			return;
		}
	}
	else if (render_pass.can_fb_wraparound)
	{
		bb.z = std::min<int>(bb.z, render_pass.scissor_hi_x_fb);
	}

	assert(bb.z < int(std::max<int>(1, fb_instance.frame.desc.FBW) * PGS_BUFFER_WIDTH_SCALE));
	assert(bb.z < int(std::max<int>(1, ctx.frame.desc.FBW) * PGS_BUFFER_WIDTH_SCALE));

	// Expand render pass BB.
	// If we expand, damage pages.
	// Writing fine-grained FB results is too costly on CPU,
	// but it is an option if we have to in certain scenarios.
	if (bb.x < current_bb.x) { rp_expands = true; current_bb.x = bb.x; }
	if (bb.y < current_bb.y) { rp_expands = true; current_bb.y = bb.y; }
	if (bb.z > current_bb.z) { rp_expands = true; current_bb.z = bb.z; }
	if (bb.w > current_bb.w) { rp_expands = true; current_bb.w = bb.w; }

	if (rp_expands)
	{
		// Damage pages.
		// This is very conservative, and potentially can trigger hazards which should not exist,
		// but this seems unlikely without solid proof that games care.
		PageRect fb_rect = compute_fb_rect();
		fb_rect.write_mask &= fb_instance.color_write_mask;
		tracker.mark_fb_write(fb_rect);

		if (fb_instance.z_sensitive)
		{
			PageRect z_rect = compute_z_rect();
			if (fb_instance.z_write)
				tracker.mark_fb_write(z_rect);
			else
				tracker.mark_fb_read(z_rect);
		}
	}

	prim_attr.bb = i16vec4{ int16_t(bb.x), int16_t(bb.y), int16_t(bb.z), int16_t(bb.w) };


	render_pass.prim[render_pass.primitive_count] = prim_attr;
	memcpy(render_pass.positions + 3 * render_pass.primitive_count, pos, sizeof(pos));
	memcpy(render_pass.attributes + 3 * render_pass.primitive_count, attr, sizeof(attr));
	render_pass.primitive_count++;
	if (field_display_width)
	{
		const ContextState &guest = registers.ctx[prim.desc.CTXT];
		if (rr5_render_main(guest.frame.bits))
			field_colour_epoch[((unsigned)guest.frame.bits & 511u) == 70]++;
		if ((rr5_render_main(guest.frame.bits) && (prim_attr.state & (1u << STATE_BIT_Z_WRITE))) ||
			rr5_render_depth_target(guest.frame.bits))
			field_depth_epoch++;
	}
	// Commit this here as well. Need to do it after flushing state, since that may reset any tracking state.
	render_pass.last_triangle_is_parallelogram_candidate = is_parallelogram_candidate;
	if (render_pass.current_primitive_is_channel_shuffle)
		render_pass.instances[render_pass.current_instance].has_channel_shuffle = true;

	// Mark state as explicitly not dirty now. If we ended up flushing render pass due to e.g. texture state,
	// some dirty bits will remain set, despite not actually being dirty.
	state_tracker.dirty_flags = 0;
	rr5_render_restore_texture_state(&ctx.clamp.bits, saved_clamp, &ctx.tex1.bits, saved_tex1, &state_tracker.dirty_flags, STATE_DIRTY_TEX_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_FEEDBACK_BIT, atlas_changed);
}

template <bool list_primitive, bool fan_primitive, bool quad, unsigned num_vertices>
void GSInterface::drawing_kick_maintain_queue()
{
	static_assert(!fan_primitive || !list_primitive, "Cannot be both fan and list primitive.");
	static_assert(num_vertices <= 3 && num_vertices >= 1, "Num vertices out of range.");
	static_assert(!quad || num_vertices != 3, "Cannot have quad primitive with 3 vertices.");

	if (fan_primitive)
	{
		/* The fan origin is the oldest entry and has to survive, so the
		 * head stays put and the middle vertex is the one overwritten. */
		vertex_queue.pos[vertex_queue.slot(1)] = vertex_queue.pos[vertex_queue.slot(2)];
		vertex_queue.attr[vertex_queue.slot(1)] = vertex_queue.attr[vertex_queue.slot(2)];
		vertex_queue.count = 2;
	}
	else if (list_primitive)
	{
		vertex_queue.count = 0;
	}

	// Strip primitive will shift queue on next vertex kick.
}

template <bool list_primitive, bool fan_primitive, bool quad, unsigned num_vertices>
void GSInterface::drawing_kick_primitive(bool adc)
{
	if (vertex_queue.count < num_vertices)
		return;

	if (!adc)
	{
		if (!draw_is_degenerate())
			drawing_kick_append<list_primitive, fan_primitive, quad, num_vertices>();
	}

	// We seem to do queue maintenance regardless after a vertex kick.
	drawing_kick_maintain_queue<list_primitive, fan_primitive, quad, num_vertices>();
}

void GSInterface::drawing_kick_invalid(bool)
{
	// Flush the queue, no nothing otherwise.
	vertex_queue.count = 0;
}

void GSInterface::drawing_kick(bool adc)
{
	(this->*draw_handler)(adc);
	post_draw_kick_handler();
}

template <PRIMType PRIM>
void GSInterface::drawing_kick(bool adc)
{
	// constexpr dispatch
	switch (PRIM)
	{
	case PRIMType::Point:
		drawing_kick_primitive<true, false, true, 1>(adc);
		break;

	case PRIMType::LineList:
		drawing_kick_primitive<true, false, false, 2>(adc);
		break;

	case PRIMType::LineStrip:
		drawing_kick_primitive<false, false, false, 2>(adc);
		break;

	case PRIMType::TriangleList:
		drawing_kick_primitive<true, false, false, 3>(adc);
		break;

	case PRIMType::TriangleStrip:
		drawing_kick_primitive<false, false, false, 3>(adc);
		break;

	case PRIMType::TriangleFan:
		drawing_kick_primitive<false, true, false, 3>(adc);
		break;

	case PRIMType::Sprite:
		drawing_kick_primitive<true, false, true, 2>(adc);
		break;

	default:
		break;
	}

	post_draw_kick_handler();
}

void GSInterface::post_draw_kick_handler()
{
	// If we have buffered up too much, flush out automatically now.
	if (render_pass.pending_palette_updates >= (CLUTInstances - 1) ||
	    render_pass.primitive_count >= MaxPrimitivesPerFlush ||
		render_pass.tex_infos.size() >= renderer.get_max_textures() ||
		render_pass.state_vectors.size() >= MaxStateVectors)
	{
		flush_pending_transfer(true);
		tracker.flush_render_pass(FlushReason::Overflow);
	}

	tracker.flush_if_memory_pressure();
}

void GSInterface::reset_vertex_queue()
{
	vertex_queue.count = 0;
	vertex_queue.head = 0;
}

template <int CTX>
void GSInterface::a_d_TEX2(uint64_t payload)
{
	ContextState &ctx = registers.ctx[CTX];
	TEX0Bits &preserve = ctx.tex0.desc;

	Reg64<TEX0Bits> tex0{payload};
	tex0.desc.TBP0 = preserve.TBP0;
	tex0.desc.TBW = preserve.TBW;
	tex0.desc.TW = preserve.TW;
	tex0.desc.TH = preserve.TH;
	tex0.desc.TCC = preserve.TCC;
	tex0.desc.TFX = preserve.TFX;

	if (CTX == 0)
		a_d_TEX0_1(tex0.bits);
	else
		a_d_TEX0_2(tex0.bits);
}

void GSInterface::check_pending_transfer()
{
	if (transfer_state.host_to_local_active &&
	    transfer_payload_qwords() >= transfer_state.required_qwords)
	{
		flush_pending_transfer(false);
	}
}

void GSInterface::flush_pending_transfer(bool keep_alive)
{
	const uint64_t *payload = transfer_state.direct ? transfer_state.direct :
		transfer_state.ring ? transfer_state.ring : transfer_state.host_to_local_payload.data();
	const size_t payload_qwords = transfer_state.direct
		? transfer_state.direct_qwords : transfer_payload_qwords();

	if (transfer_state.host_to_local_active &&
	    payload_qwords > transfer_state.last_flushed_qwords)
	{

		PageRect dst_rect = compute_page_rect(transfer_state.copy.bitbltbuf.desc.DBP,
										  transfer_state.copy.trxpos.desc.DSAX,
										  transfer_state.copy.trxpos.desc.DSAY,
		                                  transfer_state.copy.trxreg.desc.RRW,
		                                  transfer_state.copy.trxreg.desc.RRH,
		                                  transfer_state.copy.bitbltbuf.desc.DBW,
		                                  transfer_state.copy.bitbltbuf.desc.DPSM);

		bool copy_cpu = false;

		transfer_state.copy.host_data = payload;
		transfer_state.copy.host_data_size = payload_qwords * sizeof(uint64_t);
		transfer_state.copy.host_data_size_offset = transfer_state.last_flushed_qwords * sizeof(uint64_t);
		transfer_state.copy.host_data_size_required = transfer_state.required_qwords * sizeof(uint64_t);

		// This is an arbitrarily chosen value to deal with known problematic games.
		constexpr uint32_t CopyCacheHazardLimit = 400;

		// Can we resolve this on CPU timeline?
		// Only bother with cases which are known to fix hazards.
		// Also, only bother with simple cases. No partial copies, etc ...
		if (dst_rect.page_width == 1 && dst_rect.page_height == 1 &&
		    transfer_state.copy.host_data_size_offset == 0 &&
		    transfer_state.copy.host_data_size == transfer_state.copy.host_data_size_required)
		{
			if (transfer_state.copy.bitbltbuf.desc.DBP == state_tracker.last_cpu_compatible_cache_TBP0)
			{
				state_tracker.current_copy_cache_hazard_counter++;

				if (state_tracker.max_copy_cache_hazard_counter < CopyCacheHazardLimit &&
				    state_tracker.current_copy_cache_hazard_counter == CopyCacheHazardLimit)
				{
					LOGI("Detected bad copy -> cache -> copy -> cache pattern. Injecting CPU wait workaround.\n");
				}

				if (state_tracker.current_copy_cache_hazard_counter > state_tracker.max_copy_cache_hazard_counter)
				{
					state_tracker.max_copy_cache_hazard_counter = state_tracker.current_copy_cache_hazard_counter;
				}
			}
			else
				state_tracker.current_copy_cache_hazard_counter = 0;

			// Attempt a non-blocking write.
			copy_cpu = tracker.acquire_host_write(dst_rect, renderer.query_timeline());

			// Be conservative, we only want to do this for games that really need it.
			// We must have seen at least a case of N back-to-back copies which all triggered a hazard.
			// This is a hint that the game is doing something deeply questionable.
			// This number of barriers isn't all that bad on first frame (we want to avoid 1000+ barriers).
			// Once we've observed this case, we will start to stall in order to ensure fixed performance.
			bool heuristic_force_cpu_wait = state_tracker.max_copy_cache_hazard_counter >= CopyCacheHazardLimit &&
			                                state_tracker.current_copy_cache_hazard_counter > 4;

			if (!copy_cpu && heuristic_force_cpu_wait)
			{
				if (!tracker.page_is_copy_cached_sensitive(dst_rect))
				{
					// We want to avoid real race conditions. We'll just end up doing work out of order.
					uint64_t host_timeline = tracker.get_submitted_host_write_timeline(dst_rect);
					renderer.wait_timeline(host_timeline);

					// Highly speculative, but if the only concern is a stray FB write, we assume that the ordering
					// between these two is not important, since we'll be overwriting the value anyway.
					// Avoids some extremely bad feedback loops which don't seem to be relevant.
					copy_cpu = true;

					// This is unsynced, but forward to the promotion algorithms that we can ignore hazards.
					tracker.commit_punchthrough_host_write(dst_rect);
				}
				else
				{
					// If we've observed the same upload -> cache pattern over and over again,
					// we assume it's best to stall and do CPU forwarded uploads instead.
					uint64_t host_timeline = tracker.get_host_write_timeline(dst_rect);
					if (host_timeline == UINT64_MAX)
					{
						host_timeline = tracker.mark_submission_timeline(FlushReason::HostAccess);
						renderer.flush_submit(host_timeline);
					}
					renderer.wait_timeline(host_timeline);
					copy_cpu = tracker.acquire_host_write(dst_rect, renderer.query_timeline());
				}

				assert(copy_cpu);
			}
		}
		else
		{
			state_tracker.current_copy_cache_hazard_counter = 0;
		}

		if (copy_cpu)
		{
			// TODO: vram_upload.
			void *mapped = renderer.begin_host_vram_access();
			switch (transfer_state.copy.bitbltbuf.desc.DPSM)
			{
#define PSM_DISPATCH(psm) \
		case psm: \
			vram_upload<psm>(mapped, transfer_state.copy.host_data, \
			                 transfer_state.copy.bitbltbuf.desc.DBP, transfer_state.copy.bitbltbuf.desc.DBW, \
			                 transfer_state.copy.trxpos.desc.DSAX, transfer_state.copy.trxpos.desc.DSAY, \
			                 transfer_state.copy.trxreg.desc.RRW, transfer_state.copy.trxreg.desc.RRH, vram_size - 1); \
			break
			PSM_DISPATCH(PSMT4);
			PSM_DISPATCH(PSMT4HL);
			PSM_DISPATCH(PSMT4HH);
			PSM_DISPATCH(PSMT8);
			PSM_DISPATCH(PSMT8H);
			PSM_DISPATCH(PSMCT16);
			PSM_DISPATCH(PSMCT16S);
			PSM_DISPATCH(PSMZ16);
			PSM_DISPATCH(PSMZ16S);
			PSM_DISPATCH(PSMCT32);
			PSM_DISPATCH(PSMZ32);
			PSM_DISPATCH(PSMCT24);
			PSM_DISPATCH(PSMZ24);
#undef PSM_DISPATCH
			default:
				copy_cpu = false;
				break;
			}

			if (copy_cpu)
				tracker.commit_host_write(dst_rect);
		}

		if (!copy_cpu)
		{
			tracker.mark_transfer_write(dst_rect);
			renderer.copy_vram(transfer_state.copy, dst_rect);
		}

		// Very possible we just have to flush early and we never receive more image data until
		// game kicks a new transfer.
		transfer_state.last_flushed_qwords = uint32_t(payload_qwords);
		tracker.invalidate_texture_cache(render_pass.clut_instance);
		invalidate_promoted_backbuffer(transfer_state.copy.bitbltbuf.desc.DBP / PGS_BLOCKS_PER_PAGE);
	}

	if (!keep_alive)
	{
		transfer_state.host_to_local_payload.clear();
		if (transfer_state.ring)
		{
			renderer.upload_ring_end();
			transfer_state.ring = nullptr;
			transfer_state.ring_qwords = 0;
		}
		transfer_state.last_flushed_qwords = 0;
		transfer_state.host_to_local_active = false;
	}
}

void GSInterface::read_transfer_fifo(void *data, uint32_t num_128b_words)
{
	// The remaining count has to be computed from a checked comparison, not
	// from a bare subtraction: both operands are uint32_t, so once the offset
	// passes the size -- which it can, since the offset advances on every read
	// while the size is only set when a readback is initialised -- the
	// subtraction wraps to a huge value, min() then picks num_128b_words, and
	// the memcpy below reads from data() + 16 * offset, far outside the
	// vector. Observed as an access violation on the frontend thread with a
	// sign-extended source pointer, reached from GSInitAndReadFIFO.
	uint32_t remaining = 0;
	uint32_t to_copy;

	/* The whole transfer in one read: from local memory into the
	 * reader's buffer, the bytes past it zero as for a short FIFO. */
	if (transfer_state.fifo_readback_pending && transfer_state.fifo_readback_128b_offset == 0 &&
	    (uint64_t)num_128b_words * 16 >= transfer_state.fifo_readback_bytes)
	{
		transfer_state.fifo_readback_pending = false;
		fifo_readback_into(static_cast<uint8_t *>(data), transfer_state.fifo_readback_bytes);
		to_copy = transfer_state.fifo_readback_128b_size;
		if ((uint64_t)to_copy * 16 < (uint64_t)num_128b_words * 16)
			memset(static_cast<uint8_t *>(data) + 16 * to_copy, 0, (num_128b_words - to_copy) * 16);
		transfer_state.fifo_readback_128b_offset = to_copy;
		return;
	}
	fifo_readback_materialize();

	if (transfer_state.fifo_readback_128b_offset < transfer_state.fifo_readback_128b_size)
		remaining = transfer_state.fifo_readback_128b_size - transfer_state.fifo_readback_128b_offset;

	to_copy = num_128b_words < remaining ? num_128b_words : remaining;

	if (to_copy)
	{
		const uint8_t *src = transfer_state.fifo_readback.data();
		uintptr_t src_bits = (uintptr_t)src;

		// Two crash dumps from Final Fantasy X-2 fault in the memcpy below
		// with a source that is neither null nor any reachable offset from a
		// valid base: 0xffff81da01a12d30 and 0xffff8228fc9b89b0, against a
		// destination that was identical in both (the fixed EE mapping
		// GSInitAndReadFIFO passes in). Checking the allocation and bounding
		// the size did not stop it, so the array's own pointer is being
		// corrupted from outside, and copying through it takes the process
		// down before anything can be learned.
		//
		// Refuse the copy when the base cannot be a user-mode pointer and say
		// so once. The zero-fill below then covers the read, which is what a
		// short FIFO already does, and the frame survives to be looked at.
		if (!src || (src_bits >> 47) != 0)
		{
			static bool reported = false;
			if (!reported)
			{
				reported = true;
				fprintf(stderr,
				        "[paraLLEl-GS] FIFO readback base is not a valid pointer: %p "
				        "(offset %u, size %u, requested %u qwords). Returning zeroes.\n",
				        (const void *)src,
				        transfer_state.fifo_readback_128b_offset,
				        transfer_state.fifo_readback_128b_size,
				        num_128b_words);
			}
			to_copy = 0;
		}
		else
		{
			memcpy(data, src + 16 * transfer_state.fifo_readback_128b_offset, to_copy * 16);
		}
	}

	// Assume we'll read 0 if we read past the FIFO.
	if (to_copy < num_128b_words)
		memset(static_cast<uint8_t *>(data) + 16 * to_copy, 0, (num_128b_words - to_copy) * 16);

	transfer_state.fifo_readback_128b_offset += to_copy;
}

void GSInterface::init_transfer()
{

	flush_pending_transfer(false);
	fifo_readback_materialize();

	transfer_state.copy.trxdir = registers.trxdir;
	transfer_state.copy.trxreg = registers.trxreg;
	transfer_state.copy.trxpos = registers.trxpos;
	transfer_state.copy.bitbltbuf = registers.bitbltbuf;

	uint32_t XDIR = transfer_state.copy.trxdir.desc.XDIR;

	if (XDIR == LOCAL_TO_LOCAL)
	{
		PageRect dst_rect = compute_page_rect(transfer_state.copy.bitbltbuf.desc.DBP,
		                                  transfer_state.copy.trxpos.desc.DSAX,
		                                  transfer_state.copy.trxpos.desc.DSAY,
		                                  transfer_state.copy.trxreg.desc.RRW,
		                                  transfer_state.copy.trxreg.desc.RRH,
		                                  transfer_state.copy.bitbltbuf.desc.DBW,
		                                  transfer_state.copy.bitbltbuf.desc.DPSM);

		PageRect src_rect = compute_page_rect(transfer_state.copy.bitbltbuf.desc.SBP,
		                                  transfer_state.copy.trxpos.desc.SSAX,
		                                  transfer_state.copy.trxpos.desc.SSAY,
		                                  transfer_state.copy.trxreg.desc.RRW,
		                                  transfer_state.copy.trxreg.desc.RRH,
		                                  transfer_state.copy.bitbltbuf.desc.SBW,
		                                  transfer_state.copy.bitbltbuf.desc.SPSM);

		transfer_state.copy.needs_shadow_vram = tracker.mark_transfer_copy(dst_rect, src_rect);
		tracker.invalidate_texture_cache(render_pass.clut_instance);
		renderer.copy_vram(transfer_state.copy, dst_rect);
		invalidate_promoted_backbuffer(transfer_state.copy.bitbltbuf.desc.DBP / PGS_BLOCKS_PER_PAGE);
	}
	else if (XDIR == HOST_TO_LOCAL)
	{
		// Whole 64-bit words, the last one holding the end of the last
		// pixel: a transfer is not complete, and is not read, before it.
		transfer_state.required_qwords =
				(transfer_state.copy.trxreg.desc.RRW *
				transfer_state.copy.trxreg.desc.RRH *
				get_bits_per_pixel(transfer_state.copy.bitbltbuf.desc.DPSM) + 63) / 64;

		transfer_state.host_to_local_active = transfer_state.required_qwords != 0;
		transfer_state.copy.needs_shadow_vram = false;
		// Await writes to HWREG.
	}
	else if (XDIR == LOCAL_TO_HOST)
	{
		// RRW, RRH and the pixel size all come from the guest, so the product
		// is only as sane as the transfer descriptor. A stale or malformed
		// LOCAL_TO_HOST descriptor can ask for far more than the GS can hold;
		// the reserve then fails, and every later read sources from a buffer
		// that was never allocated. Bound it by what a transfer can actually
		// address -- the whole of local memory -- and treat anything past that
		// as an empty readback, which the zero-fill path below already covers.
		const uint32_t max_readback_bytes = vram_size;

		uint64_t wide_bytes = (uint64_t)transfer_state.copy.trxreg.desc.RRW *
		                      (uint64_t)transfer_state.copy.trxreg.desc.RRH *
		                      (uint64_t)get_bits_per_pixel(transfer_state.copy.bitbltbuf.desc.SPSM) / 8;

		uint32_t required_bytes = wide_bytes > (uint64_t)max_readback_bytes ? 0 : (uint32_t)wide_bytes;

		transfer_state.fifo_readback_128b_offset = 0;
		transfer_state.fifo_readback_128b_size = required_bytes / 16;
		transfer_state.fifo_readback_bytes = required_bytes;
		transfer_state.fifo_readback_pending = required_bytes != 0;
	}
}

/* The local-to-host transfer's bytes, read from local memory into dst,
 * once the GPU has written what they cover. */
void GSInterface::fifo_readback_into(uint8_t *dst, uint32_t bytes)
{
	PageRect src_rect = compute_page_rect(transfer_state.copy.bitbltbuf.desc.SBP,
									  transfer_state.copy.trxpos.desc.SSAX,
									  transfer_state.copy.trxpos.desc.SSAY,
									  transfer_state.copy.trxreg.desc.RRW,
									  transfer_state.copy.trxreg.desc.RRH,
									  transfer_state.copy.bitbltbuf.desc.SBW,
									  transfer_state.copy.bitbltbuf.desc.SPSM);

	uint64_t host_timeline = tracker.get_host_read_timeline(src_rect);

	if (hacks.unsynced_readbacks && renderer.query_timeline() < host_timeline)
	{
		memset(dst, 0, bytes);
		return;
	}

	if (host_timeline == UINT64_MAX)
	{
		host_timeline = tracker.mark_submission_timeline(FlushReason::HostAccess);
		renderer.flush_submit(host_timeline);
	}
	renderer.wait_timeline(host_timeline);

	void *mapped = renderer.begin_host_vram_access();

	switch (transfer_state.copy.bitbltbuf.desc.SPSM)
	{
#define PSM_DISPATCH(psm) \
	case psm: \
		vram_readback<psm>(dst, mapped, \
		                   transfer_state.copy.bitbltbuf.desc.SBP, transfer_state.copy.bitbltbuf.desc.SBW, \
		                   transfer_state.copy.trxpos.desc.SSAX, transfer_state.copy.trxpos.desc.SSAY, \
		                   transfer_state.copy.trxreg.desc.RRW, transfer_state.copy.trxreg.desc.RRH, vram_size - 1); \
		break
		PSM_DISPATCH(PSMCT32);
		PSM_DISPATCH(PSMZ32);
		PSM_DISPATCH(PSMCT24);
		PSM_DISPATCH(PSMZ24);
		PSM_DISPATCH(PSMCT16);
		PSM_DISPATCH(PSMCT16S);
		PSM_DISPATCH(PSMZ16);
		PSM_DISPATCH(PSMZ16S);
		PSM_DISPATCH(PSMT8);
		PSM_DISPATCH(PSMT8H);
		PSM_DISPATCH(PSMT4);
		PSM_DISPATCH(PSMT4HL);
		PSM_DISPATCH(PSMT4HH);
#undef PSM_DISPATCH

	default:
		// An invalid PSM reads zeros, not a previous readback.
		LOGW("Unrecognized FIFO readback PSM: %u\n", transfer_state.copy.bitbltbuf.desc.SPSM);
		memset(dst, 0, bytes);
		break;
	}
}

/* A local-to-host transfer not read yet, into fifo_readback, before its
 * descriptor goes or it is read a part at a time. */
void GSInterface::fifo_readback_materialize()
{
	if (!transfer_state.fifo_readback_pending)
		return;
	transfer_state.fifo_readback_pending = false;
	if (!transfer_state.fifo_readback.reserve(transfer_state.fifo_readback_bytes))
	{
		transfer_state.fifo_readback_128b_size = 0;
		return;
	}
	fifo_readback_into(transfer_state.fifo_readback.data(), transfer_state.fifo_readback_bytes);
}

void GSInterface::update_draw_handler()
{
	switch (PRIMType(registers.prim.desc.PRIM))
	{
	case PRIMType::Point:
		draw_handler = &GSInterface::drawing_kick_primitive<true, false, true, 1>;
		break;

	case PRIMType::LineList:
		draw_handler = &GSInterface::drawing_kick_primitive<true, false, false, 2>;
		break;

	case PRIMType::LineStrip:
		draw_handler = &GSInterface::drawing_kick_primitive<false, false, false, 2>;
		break;

	case PRIMType::TriangleList:
		draw_handler = &GSInterface::drawing_kick_primitive<true, false, false, 3>;
		break;

	case PRIMType::TriangleStrip:
		draw_handler = &GSInterface::drawing_kick_primitive<false, false, false, 3>;
		break;

	case PRIMType::TriangleFan:
		draw_handler = &GSInterface::drawing_kick_primitive<false, true, false, 3>;
		break;

	case PRIMType::Sprite:
		draw_handler = &GSInterface::drawing_kick_primitive<true, false, true, 2>;
		break;

	case PRIMType::Invalid:
		draw_handler = &GSInterface::drawing_kick_invalid;
		break;
	}
}

void GSInterface::update_optimized_gif_handler(uint32_t path)
{
	OptimizedPacketHandler &hand = optimized_draw_handler[path];
	hand = nullptr;

	GIFPath &gif_path = paths[path];

	// Only care about PACKED
	if (gif_path.tag.FLG != GIFTagBits::PACKED || gif_path.tag.NLOOP == 0)
		return;

	static const OptimizedPacketHandler STQRGBAXYZHandlers[] = {
		&GSInterface::packed_STQRGBAXYZ<false, PRIMType(0), 1>,
		&GSInterface::packed_STQRGBAXYZ<false, PRIMType(1), 1>,
		&GSInterface::packed_STQRGBAXYZ<false, PRIMType(2), 1>,
		&GSInterface::packed_STQRGBAXYZ<false, PRIMType(3), 1>,
		&GSInterface::packed_STQRGBAXYZ<false, PRIMType(4), 1>,
		&GSInterface::packed_STQRGBAXYZ<false, PRIMType(5), 1>,
		&GSInterface::packed_STQRGBAXYZ<false, PRIMType(6), 1>,
		&GSInterface::packed_STQRGBAXYZ<false, PRIMType(7), 1>,
	};

	static const OptimizedPacketHandler STQRGBAXYZFHandlers[] = {
		&GSInterface::packed_STQRGBAXYZ<true, PRIMType(0), 1>,
		&GSInterface::packed_STQRGBAXYZ<true, PRIMType(1), 1>,
		&GSInterface::packed_STQRGBAXYZ<true, PRIMType(2), 1>,
		&GSInterface::packed_STQRGBAXYZ<true, PRIMType(3), 1>,
		&GSInterface::packed_STQRGBAXYZ<true, PRIMType(4), 1>,
		&GSInterface::packed_STQRGBAXYZ<true, PRIMType(5), 1>,
		&GSInterface::packed_STQRGBAXYZ<true, PRIMType(6), 1>,
		&GSInterface::packed_STQRGBAXYZ<true, PRIMType(7), 1>,
	};

	static const OptimizedPacketHandler UVRGBAXYZHandlers[] = {
		&GSInterface::packed_UVRGBAXYZ<false, PRIMType(0), 1>,
		&GSInterface::packed_UVRGBAXYZ<false, PRIMType(1), 1>,
		&GSInterface::packed_UVRGBAXYZ<false, PRIMType(2), 1>,
		&GSInterface::packed_UVRGBAXYZ<false, PRIMType(3), 1>,
		&GSInterface::packed_UVRGBAXYZ<false, PRIMType(4), 1>,
		&GSInterface::packed_UVRGBAXYZ<false, PRIMType(5), 1>,
		&GSInterface::packed_UVRGBAXYZ<false, PRIMType(6), 1>,
		&GSInterface::packed_UVRGBAXYZ<false, PRIMType(7), 1>,
	};

	static const OptimizedPacketHandler UVRGBAXYZFHandlers[] = {
		&GSInterface::packed_UVRGBAXYZ<true, PRIMType(0), 1>,
		&GSInterface::packed_UVRGBAXYZ<true, PRIMType(1), 1>,
		&GSInterface::packed_UVRGBAXYZ<true, PRIMType(2), 1>,
		&GSInterface::packed_UVRGBAXYZ<true, PRIMType(3), 1>,
		&GSInterface::packed_UVRGBAXYZ<true, PRIMType(4), 1>,
		&GSInterface::packed_UVRGBAXYZ<true, PRIMType(5), 1>,
		&GSInterface::packed_UVRGBAXYZ<true, PRIMType(6), 1>,
		&GSInterface::packed_UVRGBAXYZ<true, PRIMType(7), 1>,
	};

	static const OptimizedPacketHandler ADONLYHandlers[] = {
		&GSInterface::packed_ADONLY<16>,
		&GSInterface::packed_ADONLY<1>,
		&GSInterface::packed_ADONLY<2>,
		&GSInterface::packed_ADONLY<3>,
		&GSInterface::packed_ADONLY<4>,
		&GSInterface::packed_ADONLY<5>,
		&GSInterface::packed_ADONLY<6>,
		&GSInterface::packed_ADONLY<7>,
		&GSInterface::packed_ADONLY<8>,
		&GSInterface::packed_ADONLY<9>,
		&GSInterface::packed_ADONLY<10>,
		&GSInterface::packed_ADONLY<11>,
		&GSInterface::packed_ADONLY<12>,
		&GSInterface::packed_ADONLY<13>,
		&GSInterface::packed_ADONLY<14>,
		&GSInterface::packed_ADONLY<15>,
	};

	constexpr uint64_t STQRGBAXYZ2_Mask =
			(uint32_t(GIFAddr::ST) << 0) |
			(uint32_t(GIFAddr::RGBAQ) << 4) |
			(uint32_t(GIFAddr::XYZ2) << 8);

	constexpr uint64_t STQRGBAXYZF2_Mask =
			(uint32_t(GIFAddr::ST) << 0) |
			(uint32_t(GIFAddr::RGBAQ) << 4) |
			(uint32_t(GIFAddr::XYZF2) << 8);

	constexpr uint64_t STQRGBAXYZ2_TriList_Mask =
			STQRGBAXYZ2_Mask | (STQRGBAXYZ2_Mask << 12) | (STQRGBAXYZ2_Mask << 24);
	constexpr uint64_t STQRGBAXYZF2_TriList_Mask =
			STQRGBAXYZF2_Mask | (STQRGBAXYZF2_Mask << 12) | (STQRGBAXYZF2_Mask << 24);

	constexpr uint64_t STQRGBAXYZ2_LineList_Mask =
			STQRGBAXYZ2_Mask | (STQRGBAXYZ2_Mask << 12);
	constexpr uint64_t STQRGBAXYZF2_LineList_Mask =
			STQRGBAXYZF2_Mask | (STQRGBAXYZF2_Mask << 12);

	constexpr uint64_t UVRGBAXYZ2_Mask =
			(uint32_t(GIFAddr::UV) << 0) |
			(uint32_t(GIFAddr::RGBAQ) << 4) |
			(uint32_t(GIFAddr::XYZ2) << 8);

	constexpr uint64_t UVRGBAXYZF2_Mask =
			(uint32_t(GIFAddr::UV) << 0) |
			(uint32_t(GIFAddr::RGBAQ) << 4) |
			(uint32_t(GIFAddr::XYZF2) << 8);

	constexpr uint32_t STXYZFSTRGBAXYZF_Mask =
			(uint32_t(GIFAddr::ST) << 0) |
			(uint32_t(GIFAddr::XYZF2) << 4) |
			(uint32_t(GIFAddr::ST) << 8) |
			(uint32_t(GIFAddr::RGBAQ) << 12) |
			(uint32_t(GIFAddr::XYZF2) << 16);

	constexpr uint32_t STXYZFSTRGBAXYZ_Mask =
			(uint32_t(GIFAddr::ST) << 0) |
			(uint32_t(GIFAddr::XYZ2) << 4) |
			(uint32_t(GIFAddr::ST) << 8) |
			(uint32_t(GIFAddr::RGBAQ) << 12) |
			(uint32_t(GIFAddr::XYZ2) << 16);

	uint32_t nreg = gif_path.tag.NREG;

	if (nreg == 3 && (gif_path.tag.REGS & 0xfff) == STQRGBAXYZ2_Mask)
	{
		// STQRGBAXYZ2 - Super common STQ comes before RGBA since that's how you update Q correctly,
		// and obviously XYZ2 is the vert/draw kick, so it has to be last.
		hand = STQRGBAXYZHandlers[registers.prim.desc.PRIM];
	}
	else if (nreg == 3 && (gif_path.tag.REGS & 0xfff) == STQRGBAXYZF2_Mask)
	{
		// STQRGBAXYZF2 - Super common STQ comes before RGBA since that's how you update Q correctly,
		// and obviously XYZ2 is the vert/draw kick, so it has to be last.
		hand = STQRGBAXYZFHandlers[registers.prim.desc.PRIM];
	}
	else if (nreg == 3 && (gif_path.tag.REGS & 0xfff) == UVRGBAXYZ2_Mask)
	{
		hand = UVRGBAXYZHandlers[registers.prim.desc.PRIM];
	}
	else if (nreg == 3 && (gif_path.tag.REGS & 0xfff) == UVRGBAXYZF2_Mask)
	{
		hand = UVRGBAXYZFHandlers[registers.prim.desc.PRIM];
	}
	else if (nreg == 5 &&
	         (gif_path.tag.REGS & 0xfffff) == STXYZFSTRGBAXYZF_Mask &&
	         PRIMType(registers.prim.desc.PRIM) == PRIMType::Sprite)
	{
		// Makes sense for sprite rendering. No need to specify RGBA twice. Seen in Legaia 2.
		hand = &GSInterface::packed_STXYZSTRGBAXYZ_sprite<true>;
	}
	else if (nreg == 5 &&
	         (gif_path.tag.REGS & 0xfffff) == STXYZFSTRGBAXYZ_Mask &&
	         PRIMType(registers.prim.desc.PRIM) == PRIMType::Sprite)
	{
		// Makes sense for sprite rendering. No need to specify RGBA twice. Seen in Legaia 2.
		hand = &GSInterface::packed_STXYZSTRGBAXYZ_sprite<false>;
	}
	else if (nreg == 6 &&
	         (gif_path.tag.REGS & 0xffffffull) == STQRGBAXYZ2_LineList_Mask &&
	         PRIMType(registers.prim.desc.PRIM) == PRIMType::LineList)
	{
		// Makes sense for linelist.
		hand = &GSInterface::packed_STQRGBAXYZ<false, PRIMType::LineList, 2>;
	}
	else if (nreg == 6 &&
	         (gif_path.tag.REGS & 0xffffffull) == STQRGBAXYZF2_LineList_Mask &&
	         PRIMType(registers.prim.desc.PRIM) == PRIMType::LineList)
	{
		// Makes sense for linelist.
		hand = &GSInterface::packed_STQRGBAXYZ<true, PRIMType::LineList, 2>;
	}
	else if (nreg == 9 &&
	         (gif_path.tag.REGS & 0xfffffffffull) == STQRGBAXYZ2_TriList_Mask &&
	         PRIMType(registers.prim.desc.PRIM) == PRIMType::TriangleList)
	{
		// Makes sense for trilist.
		hand = &GSInterface::packed_STQRGBAXYZ<false, PRIMType::TriangleList, 3>;
	}
	else if (nreg == 9 &&
	         (gif_path.tag.REGS & 0xfffffffffull) == STQRGBAXYZF2_TriList_Mask &&
	         PRIMType(registers.prim.desc.PRIM) == PRIMType::TriangleList)
	{
		// Makes sense for trilist.
		hand = &GSInterface::packed_STQRGBAXYZ<true, PRIMType::TriangleList, 3>;
	}
	else
	{
		constexpr uint64_t ad_only_mask = uint64_t(GIFAddr::A_D) * 0x1111111111111111ull;
		uint64_t reg_mask = nreg == 0 ? UINT64_MAX : ((1ull << (gif_path.tag.NREG * 4)) - 1);
		if ((gif_path.tag.REGS & reg_mask) == (ad_only_mask & reg_mask))
			hand = ADONLYHandlers[gif_path.tag.NREG];
	}
}

void GSInterface::a_d_PRIM(uint64_t payload)
{
	Reg64<PRIMBits> prim(payload);
	bool prim_delta = registers.prim.desc.PRIM != prim.desc.PRIM;

	if (registers.prmodecont.desc.AC)
	{
		if (registers.prim.desc.CTXT != prim.desc.CTXT)
		{
			state_tracker.dirty_flags |= STATE_DIRTY_DEGENERATE_BIT |
			                             STATE_DIRTY_PRIM_TEMPLATE_BIT |
			                             STATE_DIRTY_TEX_BIT |
			                             STATE_DIRTY_FB_BIT |
			                             STATE_DIRTY_FEEDBACK_BIT |
			                             STATE_DIRTY_SCISSOR_BIT;

			render_pass.ofx = int32_t(registers.ctx[prim.desc.CTXT].xyoffset.desc.OFX);
			render_pass.ofy = int32_t(registers.ctx[prim.desc.CTXT].xyoffset.desc.OFY);
		}

		update_internal_register(registers.prim.bits, payload,
		                         STATE_DIRTY_FEEDBACK_BIT |
		                         STATE_DIRTY_PRIM_TEMPLATE_BIT |
		                         STATE_DIRTY_TEX_BIT |
		                         STATE_DIRTY_STATE_BIT);

		if (!registers.prim.desc.TME)
			state_tracker.dirty_flags &= ~STATE_DIRTY_TEX_BIT;
	}
	else
	{
		if (registers.prim.desc.PRIM != prim.desc.PRIM && prim.desc.AA1)
			state_tracker.dirty_flags |= STATE_DIRTY_PRIM_TEMPLATE_BIT;
		registers.prim.desc.PRIM = prim.desc.PRIM;
	}

	if (prim_delta)
	{
		update_draw_handler();
		// If we're updating PRIM, optimized draw handler is either nullptr anyway,
		// or we're in ADONLY, in which case the optimized handler
		// does not care about PRIM register at all.
		// We don't really know (or should need to know) which GIFPath we're executing in here,
		// so don't try to be clever.
	}

	reset_vertex_queue();

}

void GSInterface::a_d_RGBAQ(uint64_t payload)
{
	registers.rgbaq.bits = payload;
}

void GSInterface::a_d_RGBAQUndocumented(uint64_t payload)
{
	// Ridge Racer V.
	a_d_RGBAQ(payload);
}

void GSInterface::a_d_ST(uint64_t payload)
{
	registers.st.bits = payload;
}

void GSInterface::a_d_UV(uint64_t payload)
{
	registers.uv.bits = payload;
}

void GSInterface::a_d_XYZF2(uint64_t payload)
{
	vertex_kick_xyzf(payload);
	drawing_kick(false);
}

void GSInterface::a_d_XYZ2(uint64_t payload)
{
	vertex_kick_xyz(payload);
	drawing_kick(false);
}

void GSInterface::a_d_TEX0_1(uint64_t payload)
{
	update_internal_register(registers.ctx[0].tex0.bits, payload,
	                         STATE_DIRTY_FEEDBACK_BIT | STATE_DIRTY_STATE_BIT |
	                         STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_TEX_BIT);
	handle_tex0_write(0);
	handle_miptbl_gen(0);
}

void GSInterface::a_d_TEX0_2(uint64_t payload)
{
	update_internal_register(registers.ctx[1].tex0.bits, payload,
	                         STATE_DIRTY_FEEDBACK_BIT | STATE_DIRTY_STATE_BIT |
	                         STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_TEX_BIT);
	handle_tex0_write(1);
	handle_miptbl_gen(1);
}

void GSInterface::a_d_CLAMP_1(uint64_t payload)
{
	update_internal_register(registers.ctx[0].clamp.bits, payload,
	                         STATE_DIRTY_FEEDBACK_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_TEX_BIT);
}

void GSInterface::a_d_CLAMP_2(uint64_t payload)
{
	update_internal_register(registers.ctx[1].clamp.bits, payload,
	                         STATE_DIRTY_FEEDBACK_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_TEX_BIT);
}

void GSInterface::a_d_FOG(uint64_t payload)
{
	registers.fog.bits = payload;
}

void GSInterface::a_d_XYZF3(uint64_t payload)
{
	vertex_kick_xyzf(payload);
	drawing_kick(true);
}

void GSInterface::a_d_XYZ3(uint64_t payload)
{
	vertex_kick_xyz(payload);
	drawing_kick(true);
}

void GSInterface::a_d_TEX1_1(uint64_t payload)
{
	update_internal_register(registers.ctx[0].tex1.bits, payload,
	                         STATE_DIRTY_FEEDBACK_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_TEX_BIT);
}

void GSInterface::a_d_TEX1_2(uint64_t payload)
{
	update_internal_register(registers.ctx[1].tex1.bits, payload,
	                         STATE_DIRTY_FEEDBACK_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_TEX_BIT);
}

void GSInterface::a_d_TEX2_1(uint64_t payload) { a_d_TEX2<0>(payload); }
void GSInterface::a_d_TEX2_2(uint64_t payload) { a_d_TEX2<1>(payload); }
void GSInterface::a_d_XYOFFSET_1(uint64_t payload)
{
	registers.ctx[0].xyoffset.bits = payload;

	if (registers.prim.desc.CTXT == 0)
	{
		render_pass.ofx = int32_t(registers.ctx[0].xyoffset.desc.OFX);
		render_pass.ofy = int32_t(registers.ctx[0].xyoffset.desc.OFY);
	}
}

void GSInterface::a_d_XYOFFSET_2(uint64_t payload)
{
	registers.ctx[1].xyoffset.bits = payload;

	if (registers.prim.desc.CTXT == 1)
	{
		render_pass.ofx = int32_t(registers.ctx[1].xyoffset.desc.OFX);
		render_pass.ofy = int32_t(registers.ctx[1].xyoffset.desc.OFY);
	}
}

void GSInterface::a_d_PRMODECONT(uint64_t payload)
{
	registers.prmodecont.bits = payload;
}

void GSInterface::a_d_PRMODE(uint64_t payload)
{
	if (!registers.prmodecont.desc.AC)
	{
		Reg64<PRIMBits> prim{payload};
		prim.desc.PRIM = registers.prim.desc.PRIM;

		if (registers.prim.desc.CTXT != prim.desc.CTXT)
		{
			state_tracker.dirty_flags |= STATE_DIRTY_DEGENERATE_BIT |
			                             STATE_DIRTY_PRIM_TEMPLATE_BIT |
			                             STATE_DIRTY_TEX_BIT |
			                             STATE_DIRTY_FB_BIT |
			                             STATE_DIRTY_FEEDBACK_BIT |
			                             STATE_DIRTY_SCISSOR_BIT;

			render_pass.ofx = int32_t(registers.ctx[prim.desc.CTXT].xyoffset.desc.OFX);
			render_pass.ofy = int32_t(registers.ctx[prim.desc.CTXT].xyoffset.desc.OFY);
		}

		update_internal_register(registers.prim.bits, prim.bits,
		                         STATE_DIRTY_FEEDBACK_BIT |
		                         STATE_DIRTY_PRIM_TEMPLATE_BIT |
		                         STATE_DIRTY_TEX_BIT |
		                         STATE_DIRTY_STATE_BIT);

		if (!registers.prim.desc.TME)
			state_tracker.dirty_flags &= ~STATE_DIRTY_TEX_BIT;
	}
}
void GSInterface::a_d_TEXCLUT(uint64_t payload)
{
	registers.texclut.bits = payload;
}

void GSInterface::a_d_SCANMSK(uint64_t payload)
{
	update_internal_register(registers.scanmsk.bits, payload,
	                         STATE_DIRTY_PRIM_TEMPLATE_BIT);
}

void GSInterface::a_d_MIPTBP1_1(uint64_t payload)
{
	update_internal_register(registers.ctx[0].miptbl_1_3.bits, payload,
	                         STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_TEX_BIT);
}

void GSInterface::a_d_MIPTBP1_2(uint64_t payload)
{
	update_internal_register(registers.ctx[1].miptbl_1_3.bits, payload,
	                         STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_TEX_BIT);
}

void GSInterface::a_d_MIPTBP2_1(uint64_t payload)
{
	update_internal_register(registers.ctx[0].miptbl_4_6.bits, payload,
	                         STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_TEX_BIT);
}

void GSInterface::a_d_MIPTBP2_2(uint64_t payload)
{
	update_internal_register(registers.ctx[1].miptbl_4_6.bits, payload,
	                         STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_TEX_BIT);
}

void GSInterface::a_d_TEXA(uint64_t payload)
{
	update_internal_register(registers.texa.bits, payload,
	                         STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_TEX_BIT);
}

void GSInterface::a_d_FOGCOL(uint64_t payload)
{
	registers.fogcol.bits = payload;
	/* The cached primitive record carries the fog colour. */
	state_tracker.dirty_flags |= STATE_DIRTY_PRIM_TEMPLATE_BIT;
}

void GSInterface::a_d_TEXFLUSH(uint64_t)
{
	// We cannot rely on TEXFLUSH fully, unfortunately.
	// We'll have to rely on our own tracking,
	// but there are some edge cases where TEXFLUSH is a useful heuristic.

	// This is relevant for textures which are held during a render pass.
	// If game never uses texflush, we should probably ignore any potential feedback hazards which are very unlikely to be real hazards.
	// Newly seen textures ignore texflush however, since games screw that up regularly.
	// We don't want to commit to updating the counter just yet however.
	// We want to make sure this TEXFLUSH is actually targeting a real, cached texture that needs to be invalidated.
	// If it's a new texture we have yet to cache, we will speculate that this is most likely
	// a TEXFLUSH that attempts to invalidate the new texture, and we should not increase the counter.
	state_tracker.texflush_counter_pending = true;
}

void GSInterface::a_d_SCISSOR_1(uint64_t payload)
{
	update_internal_register(registers.ctx[0].scissor.bits, payload,
	                         STATE_DIRTY_SCISSOR_BIT | STATE_DIRTY_DEGENERATE_BIT);
}

void GSInterface::a_d_SCISSOR_2(uint64_t payload)
{
	update_internal_register(registers.ctx[1].scissor.bits, payload,
	                         STATE_DIRTY_SCISSOR_BIT | STATE_DIRTY_DEGENERATE_BIT);
}

void GSInterface::a_d_ALPHA_1(uint64_t payload)
{
	update_internal_register(registers.ctx[0].alpha.bits, payload,
	                         STATE_DIRTY_STATE_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_DEGENERATE_BIT);
}

void GSInterface::a_d_ALPHA_2(uint64_t payload)
{
	update_internal_register(registers.ctx[1].alpha.bits, payload,
	                         STATE_DIRTY_STATE_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_DEGENERATE_BIT);
}

void GSInterface::a_d_DIMX(uint64_t payload)
{
	update_internal_register(registers.dimx.bits, payload, STATE_DIRTY_STATE_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT);
}

void GSInterface::a_d_DTHE(uint64_t payload)
{
	update_internal_register(registers.dthe.bits, payload, STATE_DIRTY_STATE_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT);
}

void GSInterface::a_d_COLCLAMP(uint64_t payload)
{
	update_internal_register(registers.colclamp.bits, payload, STATE_DIRTY_STATE_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT);
}

void GSInterface::a_d_TEST_1(uint64_t payload)
{
	update_internal_register(registers.ctx[0].test.bits, payload,
	                         STATE_DIRTY_DEGENERATE_BIT |
	                         STATE_DIRTY_STATE_BIT |
	                         STATE_DIRTY_PRIM_TEMPLATE_BIT);
}

void GSInterface::a_d_TEST_2(uint64_t payload)
{
	update_internal_register(registers.ctx[1].test.bits, payload,
	                         STATE_DIRTY_DEGENERATE_BIT |
	                         STATE_DIRTY_STATE_BIT |
	                         STATE_DIRTY_PRIM_TEMPLATE_BIT);
}

void GSInterface::a_d_PABE(uint64_t payload)
{
	update_internal_register(registers.pabe.bits, payload, STATE_DIRTY_STATE_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT);
}

void GSInterface::a_d_FBA_1(uint64_t payload)
{
	update_internal_register(registers.ctx[0].fba.bits, payload, STATE_DIRTY_STATE_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT);
}

void GSInterface::a_d_FBA_2(uint64_t payload)
{
	update_internal_register(registers.ctx[1].fba.bits, payload, STATE_DIRTY_STATE_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT);
}

void GSInterface::update_internal_register(uint64_t &reg, uint64_t value, StateDirtyFlags flags)
{
	if (reg != value)
	{
		reg = value;
		state_tracker.dirty_flags |= flags;
	}
}

void GSInterface::a_d_FRAME_1(uint64_t payload)
{

	update_internal_register(registers.ctx[0].frame.bits, payload,
	                         STATE_DIRTY_DEGENERATE_BIT | STATE_DIRTY_FEEDBACK_BIT |
	                         STATE_DIRTY_TEX_BIT | STATE_DIRTY_FB_BIT |
	                         STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_SCISSOR_BIT);
}

void GSInterface::a_d_FRAME_2(uint64_t payload)
{

	update_internal_register(registers.ctx[1].frame.bits, payload,
	                         STATE_DIRTY_DEGENERATE_BIT | STATE_DIRTY_FEEDBACK_BIT |
	                         STATE_DIRTY_TEX_BIT | STATE_DIRTY_FB_BIT |
	                         STATE_DIRTY_PRIM_TEMPLATE_BIT | STATE_DIRTY_SCISSOR_BIT);
}

void GSInterface::a_d_ZBUF_1(uint64_t payload)
{
	update_internal_register(registers.ctx[0].zbuf.bits, payload,
	                         STATE_DIRTY_FEEDBACK_BIT | STATE_DIRTY_DEGENERATE_BIT |
	                         STATE_DIRTY_TEX_BIT | STATE_DIRTY_FB_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT);
}

void GSInterface::a_d_ZBUF_2(uint64_t payload)
{
	update_internal_register(registers.ctx[1].zbuf.bits, payload,
	                         STATE_DIRTY_FEEDBACK_BIT | STATE_DIRTY_DEGENERATE_BIT |
	                         STATE_DIRTY_TEX_BIT | STATE_DIRTY_FB_BIT | STATE_DIRTY_PRIM_TEMPLATE_BIT);
}

void GSInterface::a_d_BITBLTBUF(uint64_t payload)
{
	registers.bitbltbuf.bits = payload;
}

void GSInterface::a_d_TRXPOS(uint64_t payload)
{
	registers.trxpos.bits = payload;
}

void GSInterface::a_d_TRXREG(uint64_t payload)
{
	registers.trxreg.bits = payload;
}

void GSInterface::a_d_TRXDIR(uint64_t payload)
{
	registers.trxdir.bits = payload;
	init_transfer();
}

// Normally this is written by GIFTag + IMAGE, which effectively spams HWREG with data,
// but nothing stops application from writing HWREG on its own.
/* A transfer's packets gathered: into the upload ring the copies read
 * when it has room for the whole transfer (what follows the transfer's
 * last word is not taken), else into the payload vector. */
void GSInterface::transfer_append(const uint64_t *payload, size_t count)
{
	if (!transfer_state.ring && transfer_state.host_to_local_payload.empty())
		transfer_state.ring = reinterpret_cast<uint64_t *>(
				renderer.upload_ring_begin(size_t(transfer_state.required_qwords) * sizeof(uint64_t)));
	if (transfer_state.ring)
	{
		const size_t room = transfer_state.required_qwords - transfer_state.ring_qwords;
		const size_t n = count < room ? count : room;
		memcpy(transfer_state.ring + transfer_state.ring_qwords, payload, n * sizeof(uint64_t));
		transfer_state.ring_qwords += uint32_t(n);
	}
	else
		transfer_state.host_to_local_payload.insert(transfer_state.host_to_local_payload.end(),
		                                            payload, payload + count);
}

size_t GSInterface::transfer_payload_qwords() const
{
	return transfer_state.ring ? transfer_state.ring_qwords : transfer_state.host_to_local_payload.size();
}

void GSInterface::a_d_HWREG(uint64_t payload)
{
	if (transfer_state.host_to_local_active)
	{
		transfer_append(&payload, 1);
		// Flush out transfer if enough data has been received.
		check_pending_transfer();
	}
}

void GSInterface::a_d_HWREG_multi(const uint64_t *payload, size_t count)
{
	if (transfer_state.host_to_local_active)
	{
		/* The whole transfer in this packet: flushed from it as it lies. */
		if (transfer_payload_qwords() == 0 && count >= transfer_state.required_qwords)
		{
			transfer_state.direct        = payload;
			transfer_state.direct_qwords = count;
			flush_pending_transfer(false);
			transfer_state.direct        = nullptr;
			transfer_state.direct_qwords = 0;
			return;
		}
		transfer_append(payload, count);
		// Flush out transfer if enough data has been received.
		check_pending_transfer();
	}
}

// SIGNAL, FINISH and LABEL: nothing in the core listens for them (the
// GS side of the core handles CSR), so the writes have no effect here.
void GSInterface::a_d_SIGNAL(uint64_t) {}
void GSInterface::a_d_FINISH(uint64_t) {}
void GSInterface::a_d_LABEL(uint64_t) {}

void GSInterface::reglist_nop(uint64_t) {}
void GSInterface::packed_nop(const void *) {}

template <GSInterface::RegListHandler Handler>
void GSInterface::packed_a_d_forward(const void *words)
{
	(this->*Handler)(*static_cast<const uint64_t *>(words));
}

void GSInterface::packed_RGBAQ(const void *words)
{
	const PackedRGBAQBits &rgba = *static_cast<const PackedRGBAQBits *>(words);
	registers.rgbaq.desc.R = rgba.R;
	registers.rgbaq.desc.G = rgba.G;
	registers.rgbaq.desc.B = rgba.B;
	registers.rgbaq.desc.A = rgba.A;
	registers.rgbaq.desc.Q = registers.internal_q;

}

void GSInterface::packed_ST(const void *words)
{
	const PackedSTBits &st = *static_cast<const PackedSTBits *>(words);
	registers.st.desc.S = st.S;
	registers.st.desc.T = st.T;
	registers.internal_q = st.Q;

}

void GSInterface::packed_UV(const void *words)
{
	const PackedUVBits &uv = *static_cast<const PackedUVBits *>(words);
	registers.uv.desc.U = uv.U;
	registers.uv.desc.V = uv.V;
}

template <bool ADC>
void GSInterface::packed_XYZF(const void *words)
{
	const PackedXYZFBits &xyzf = *static_cast<const PackedXYZFBits *>(words);
	bool adc = ADC || xyzf.ADC;

	Reg64<XYZFBits> bits = {};
	bits.desc.X = xyzf.X;
	bits.desc.Y = xyzf.Y;
	bits.desc.Z = xyzf.Z;
	bits.desc.F = xyzf.F;
	uint32_t raw_z;
	memcpy(&raw_z, static_cast<const uint8_t *>(words) + 8, sizeof(raw_z));
	vertex_kick_xyzf(bits, raw_z, true);

	drawing_kick(adc);
}

template <bool ADC>
void GSInterface::packed_XYZ(const void *words)
{
	const PackedXYZBits &xyz = *static_cast<const PackedXYZBits *>(words);
	bool adc = ADC || xyz.ADC;

	Reg64<XYZBits> bits = {};
	bits.desc.X = xyz.X;
	bits.desc.Y = xyz.Y;
	bits.desc.Z = xyz.Z;
	vertex_kick_xyz(bits);

	drawing_kick(adc);
}

template <bool ADC, bool FOG, PRIMType PRIM>
void GSInterface::packed_XYZ(const void *words)
{
	bool adc;

	if (FOG)
	{
		const PackedXYZFBits &xyzf = *static_cast<const PackedXYZFBits *>(words);
		Reg64<XYZFBits> bits = {};
		bits.desc.X = xyzf.X;
		bits.desc.Y = xyzf.Y;
		bits.desc.Z = xyzf.Z;
		bits.desc.F = xyzf.F;
		uint32_t raw_z;
		memcpy(&raw_z, static_cast<const uint8_t *>(words) + 8, sizeof(raw_z));
		vertex_kick_xyzf(bits, raw_z, true);
		adc = ADC || xyzf.ADC;
	}
	else
	{
		const PackedXYZBits &xyz = *static_cast<const PackedXYZBits *>(words);
		Reg64<XYZBits> bits = {};
		bits.desc.X = xyz.X;
		bits.desc.Y = xyz.Y;
		bits.desc.Z = xyz.Z;
		vertex_kick_xyz(bits);
		adc = ADC || xyz.ADC;
	}

	drawing_kick<PRIM>(adc);
}

template <bool FOG, PRIMType PRIM, int factor>
void GSInterface::packed_STQRGBAXYZ(const void *words_, uint32_t num_vertices)
{
	const uint8_t *words = static_cast<const uint8_t *>(words_);
	num_vertices *= factor;

	for (uint32_t i = 0; i < num_vertices; i++, words += 48)
	{
		packed_ST(words + 0);
		packed_RGBAQ(words + 16);
		packed_XYZ<false, FOG, PRIM>(words + 32);
	}
}

template <bool FOG, PRIMType PRIM, int factor>
void GSInterface::packed_UVRGBAXYZ(const void *words_, uint32_t num_vertices)
{
	const uint8_t *words = static_cast<const uint8_t *>(words_);
	num_vertices *= factor;

	for (uint32_t i = 0; i < num_vertices; i++, words += 48)
	{
		packed_UV(words + 0);
		packed_RGBAQ(words + 16);
		packed_XYZ<false, FOG, PRIM>(words + 32);
	}
}

template <bool FOG>
void GSInterface::packed_STXYZSTRGBAXYZ_sprite(const void *words_, uint32_t num_sprites)
{
	const uint8_t *words = static_cast<const uint8_t *>(words_);
	for (uint32_t i = 0; i < num_sprites; i++, words += 80)
	{
		packed_ST(words + 0);
		packed_XYZ<false, FOG, PRIMType::Sprite>(words + 16);
		packed_ST(words + 32);
		packed_RGBAQ(words + 48);
		packed_XYZ<false, FOG, PRIMType::Sprite>(words + 64);
	}
}

void GSInterface::packed_FOG(const void *words)
{
	const PackedFOGBits &fog = *static_cast<const PackedFOGBits *>(words);
	registers.fog.desc.FOG = fog.F;
}

void GSInterface::setup_handlers()
{
	for (RegListHandler &h : ad_handlers)
		h = &GSInterface::reglist_nop;
	for (RegListHandler &h : reglist_handlers)
		h = &GSInterface::reglist_nop;
	for (PackedHandler &h : packed_handlers)
		h = &GSInterface::packed_nop;

	draw_handler = &GSInterface::drawing_kick_invalid;

#define DECL_REG(reg, addr) ad_handlers[addr] = &GSInterface::a_d_##reg;
#include "gs_register_addr.hpp"
#undef DECL_REG

	reglist_handlers[int(GIFAddr::PRIM)] = &GSInterface::a_d_PRIM;
	reglist_handlers[int(GIFAddr::RGBAQ)] = &GSInterface::a_d_RGBAQ;
	reglist_handlers[int(GIFAddr::ST)] = &GSInterface::a_d_ST;
	reglist_handlers[int(GIFAddr::UV)] = &GSInterface::a_d_UV;
	reglist_handlers[int(GIFAddr::XYZF2)] = &GSInterface::a_d_XYZF2;
	reglist_handlers[int(GIFAddr::XYZ2)] = &GSInterface::a_d_XYZ2;
	reglist_handlers[int(GIFAddr::TEX0_1)] = &GSInterface::a_d_TEX0_1;
	reglist_handlers[int(GIFAddr::TEX0_2)] = &GSInterface::a_d_TEX0_2;
	reglist_handlers[int(GIFAddr::CLAMP_1)] = &GSInterface::a_d_CLAMP_1;
	reglist_handlers[int(GIFAddr::CLAMP_2)] = &GSInterface::a_d_CLAMP_2;
	reglist_handlers[int(GIFAddr::FOG)] = &GSInterface::a_d_FOG;
	reglist_handlers[int(GIFAddr::XYZF3)] = &GSInterface::a_d_XYZF3;
	reglist_handlers[int(GIFAddr::XYZ3)] = &GSInterface::a_d_XYZ3;

	packed_handlers[int(GIFAddr::PRIM)] = &GSInterface::packed_a_d_forward<&GSInterface::a_d_PRIM>;
	packed_handlers[int(GIFAddr::RGBAQ)] = &GSInterface::packed_RGBAQ;
	packed_handlers[int(GIFAddr::ST)] = &GSInterface::packed_ST;
	packed_handlers[int(GIFAddr::UV)] = &GSInterface::packed_UV;
	packed_handlers[int(GIFAddr::TEX0_1)] = &GSInterface::packed_a_d_forward<&GSInterface::a_d_TEX0_1>;
	packed_handlers[int(GIFAddr::TEX0_2)] = &GSInterface::packed_a_d_forward<&GSInterface::a_d_TEX0_2>;
	packed_handlers[int(GIFAddr::CLAMP_1)] = &GSInterface::packed_a_d_forward<&GSInterface::a_d_CLAMP_1>;
	packed_handlers[int(GIFAddr::CLAMP_2)] = &GSInterface::packed_a_d_forward<&GSInterface::a_d_CLAMP_2>;
	packed_handlers[int(GIFAddr::FOG)] = &GSInterface::packed_FOG;
	packed_handlers[int(GIFAddr::XYZF2)] = &GSInterface::packed_XYZF<false>;
	packed_handlers[int(GIFAddr::XYZ2)] = &GSInterface::packed_XYZ<false>;
	packed_handlers[int(GIFAddr::XYZF3)] = &GSInterface::packed_XYZF<true>;
	packed_handlers[int(GIFAddr::XYZ3)] = &GSInterface::packed_XYZ<true>;
}

void *GSInterface::map_vram_write(size_t offset, size_t size)
{
	restore_rr5_wrapped_depth();
	if (!size)
		return nullptr;

	size_t begin_page = offset / PageSize;
	size_t end_page = (offset + size - 1) / PageSize;

	PageRect page_rect = {};
	page_rect.base_page = begin_page;
	page_rect.page_width = end_page - begin_page + 1;
	page_rect.page_height = 1;
	page_rect.block_mask = UINT32_MAX;
	page_rect.write_mask = UINT32_MAX;

	uint64_t host_write_timeline = tracker.get_host_write_timeline(page_rect);
	if (host_write_timeline == UINT64_MAX)
	{
		host_write_timeline = tracker.mark_submission_timeline(FlushReason::HostAccess);
		renderer.flush_submit(host_write_timeline);
	}

	renderer.wait_timeline(host_write_timeline);

	return static_cast<uint8_t *>(renderer.begin_host_vram_access()) + offset;
}

void GSInterface::end_vram_write(size_t offset, size_t size)
{
	if (!size)
		return;

	size_t begin_page = offset / PageSize;
	size_t end_page = (offset + size - 1) / PageSize;

	PageRect page_rect = {};
	page_rect.base_page = begin_page;
	page_rect.page_width = end_page - begin_page + 1;
	page_rect.page_height = 1;
	page_rect.block_mask = UINT32_MAX;
	page_rect.write_mask = UINT32_MAX;

	renderer.end_host_write_vram_access();
	tracker.commit_host_write(page_rect);
}

const void *GSInterface::map_vram_read(size_t offset, size_t size)
{
	restore_rr5_wrapped_depth();
	if (!size)
		return nullptr;

	size_t begin_page = offset / PageSize;
	size_t end_page = (offset + size - 1) / PageSize;

	PageRect page_rect = {};
	page_rect.base_page = begin_page;
	page_rect.page_width = end_page - begin_page + 1;
	page_rect.page_height = 1;
	page_rect.block_mask = UINT32_MAX;
	page_rect.write_mask = UINT32_MAX;

	uint64_t host_read_timeline = tracker.get_host_read_timeline(page_rect);
	if (host_read_timeline == UINT64_MAX)
	{
		host_read_timeline = tracker.mark_submission_timeline(FlushReason::HostAccess);
		renderer.flush_submit(host_read_timeline);
	}

	renderer.wait_timeline(host_read_timeline);

	return static_cast<const uint8_t *>(renderer.begin_host_vram_access()) + offset;
}

void GSInterface::flush()
{
	restore_rr5_wrapped_depth();
	flush_pending_transfer(true);
	uint64_t value = tracker.mark_submission_timeline();
	renderer.flush_submit(value);
}

void GSInterface::clobber_register_state()
{
	field_full_overlay = false;
	/* Derived views are not serialized. Rebuild them from restored native
	 * state and VRAM before the first byte-wise framebuffer lookup. */
	if (field_display_width)
	{
		field_colour_epoch[0]++;
		field_colour_epoch[1]++;
		field_depth_epoch++;
		field_native_depth_epoch = UINT64_MAX;
		field_depth_spilled = false;
	}
	state_tracker.dirty_flags = STATE_DIRTY_ALL_BITS;
	// The vertex offset follows the context's XYOFFSET, as its writes keep it.
	render_pass.ofx = int32_t(registers.ctx[registers.prim.desc.CTXT].xyoffset.desc.OFX);
	render_pass.ofy = int32_t(registers.ctx[registers.prim.desc.CTXT].xyoffset.desc.OFY);
	update_draw_handler();
	// We don't know which path will start executing so we cannot infer anything from pending GIFTags.
	// Defer until we receive a fresh GIFTag header.
	for (uint32_t i = 0; i < 4; i++)
		update_optimized_gif_handler(i);
}

void GSInterface::write_register(RegisterAddr addr, uint64_t payload)
{
	(this->*ad_handlers[int(addr)])(payload);
}

template <int count>
void GSInterface::packed_ADONLY(const void *words, uint32_t num_loops)
{
	const Reg128<PackedADBits> *ad = static_cast<const Reg128<PackedADBits> *>(words);
	for (uint32_t i = 0; i < num_loops; i++)
		for (int j = 0; j < count; j++, ad++)
			write_register(RegisterAddr(ad->desc.ADDR), ad->desc.data);
}

void GSInterface::gif_transfer(uint32_t path_index, const void *data, size_t size)
{
	// Transfers are in units of 128 bits.
	assert(path_index < 4);
	assert(size % 16 == 0);
	size /= 16;
	GIFPath &path = paths[path_index];

	if (size == 0)
		return;

	const GIFTagBits *qwords = static_cast<const GIFTagBits *>(data);
	const uint64_t *word64 = static_cast<const uint64_t *>(data);

	// This can be optimized a lot, but keep it simple for now.

	uint32_t nreg = path.tag.NREG == 0 ? 16 : path.tag.NREG;

	for (size_t i = 0; i < size; )
	{
		bool needs_gif_tag = path.loop == path.tag.NLOOP;
		if (needs_gif_tag)
		{
			path.tag = qwords[i];
			if (path.tag.FLG == GIFTagBits::PACKED && path.tag.PRE != 0 && path.tag.NLOOP)
			{
				// Set PRIM register.
				a_d_PRIM(path.tag.PRIM);
			}

			update_optimized_gif_handler(path_index);

			path.loop = 0;
			path.reg = 0;
			i++;
			nreg = path.tag.NREG == 0 ? 16 : path.tag.NREG;

			if (path.tag.NLOOP)
				registers.internal_q = 1.0f;
		}
		else
		{
			if (path.reg == 0 && optimized_draw_handler[path_index])
			{
				// Should this divide be optimized to use divide by constant trick?
				uint32_t nloops_to_run = std::min<uint32_t>(size / nreg, path.tag.NLOOP - path.loop);
				{
					PROFILE_SCOPE(ZONE_GS_DRAWKICK);
					(this->*optimized_draw_handler[path_index])(&qwords[i], nloops_to_run);
				}
				i += nloops_to_run * nreg;
				path.loop += nloops_to_run;
			}
			else if (path.tag.FLG == GIFTagBits::PACKED)
			{
				uint32_t addr = uint32_t(path.tag.REGS >> (4 * path.reg)) & 0xf;
				path.reg++;

				if (GIFAddr(addr) == GIFAddr::A_D)
				{
					PROFILE_SCOPE(ZONE_GS_REGWRITE);
					const Reg128<PackedADBits> *ad = reinterpret_cast<const Reg128<PackedADBits> *>(&qwords[i]);
					write_register(RegisterAddr(ad->desc.ADDR), ad->desc.data);
				}
				else
					(this->*packed_handlers[addr])(&qwords[i]);

				i++;

				bool end_of_loop = path.reg == nreg;
				if (end_of_loop)
				{
					path.loop++;
					path.reg = 0;
				}
			}
			else if (path.tag.FLG == GIFTagBits::REGLIST)
			{
				// Number of 128-bit words is ceil(NLOOP * NREG / 2).
				// Loops can be tightly packed if NREG is odd.

				for (uint32_t j = 0; j < 2; j++)
				{
					uint32_t addr = uint32_t(path.tag.REGS >> (4 * path.reg)) & 0xf;
					path.reg++;
					(this->*reglist_handlers[addr])(word64[2 * i + j]);

					bool end_of_loop = path.reg == nreg;
					if (end_of_loop)
					{
						path.loop++;
						path.reg = 0;
						if (path.loop == path.tag.NLOOP)
							break;
					}
				}

				i++;
			}
			else
			{
				// IMAGE
				// Spam HWREG.
				size_t num_loops = std::min<size_t>(size - i, path.tag.NLOOP - path.loop);
				a_d_HWREG_multi(word64 + 2 * i, num_loops * 2);
				i += num_loops;
				path.loop += num_loops;
			}
		}
	}
}

RegisterState &GSInterface::get_register_state()
{
	return registers;
}

PrivRegisterState &GSInterface::get_priv_register_state()
{
	return priv_registers;
}

GIFPath &GSInterface::get_gif_path(uint32_t path)
{
	return paths[path];
}

void GSInterface::set_hacks(const Hacks &hacks_)
{
	hacks = hacks_;

	if (!hacks.backbuffer_promotion)
	{
		for (PromotedBackbuffer &b : promoted_backbuffers)
			b = {};
		num_promoted_backbuffers = 0;
	}
}

PromotedBackbuffer *GSInterface::find_promoted_backbuffer(uint32_t fbp)
{
	for (uint32_t i = 0; i < num_promoted_backbuffers; i++)
		if (promoted_backbuffers[i].FBP == fbp)
			return &promoted_backbuffers[i];

	return nullptr;
}

void GSInterface::invalidate_promoted_backbuffer(uint32_t fbp)
{
	for (uint32_t i = 0; i < num_promoted_backbuffers; i++)
		if (promoted_backbuffers[i].FBP == fbp)
			promoted_backbuffers[i].img.reset();
}

void GSInterface::promote_render_pass_to_backbuffer(const RenderPass &rp)
{
	if (!hacks.backbuffer_promotion)
		return;

	for (uint32_t instance = 0; instance < rp.num_instances; instance++)
	{
		const RenderPass::Instance &inst = rp.instances[instance];
		uint32_t fbp = inst.fb.frame.desc.page(vram_size);
		PromotedBackbuffer *promoted = find_promoted_backbuffer(fbp);
		if (!promoted)
			continue;

		promoted->img.reset();

		ivec2 lo = { INT32_MAX, INT32_MAX };
		ivec2 hi = { INT32_MIN, INT32_MIN };
		bool is_valid_blit = true;
		uint32_t promoted_tex_index = UINT32_MAX;

		for (uint32_t prim = 0; prim < rp.num_primitives; prim++)
		{
			uint32_t state = render_pass.prim[prim].state;
			uint32_t state_index = (state >> STATE_INDEX_BIT_OFFSET) & ((1 << STATE_INDEX_BIT_COUNT) - 1);
			uint32_t prim_instance = (state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) &
			                         ((1 << STATE_VERTEX_RENDER_PASS_INSTANCE_COUNT) - 1);

			if (prim_instance != instance)
				continue;

			if ((state & (1u << STATE_BIT_SPRITE)) == 0)
			{
				is_valid_blit = false;
				break;
			}

			StateVector &s = render_pass.state_vectors[state_index];
			if ((s.combiner & COMBINER_TME_BIT) == 0)
			{
				is_valid_blit = false;
				break;
			}

			uint32_t tex_index = (render_pass.prim[prim].tex >> TEX_TEXTURE_INDEX_OFFSET) &
			                     ((1 << TEX_TEXTURE_INDEX_BITS) - 1);

			// Ignore texture feedback.
			if (tex_index >= rp.num_textures)
			{
				is_valid_blit = false;
				break;
			}

			if (promoted_tex_index != UINT32_MAX && tex_index != promoted_tex_index)
			{
				is_valid_blit = false;
				break;
			}

			promoted_tex_index = tex_index;

			// Ignore if mipmapped.
			if (rp.textures[tex_index].view->get_image().get_create_info().levels > 1)
			{
				is_valid_blit = false;
				break;
			}

			ivec2 uv0;
			ivec2 uv1;

			// Crude heuristic, just look at the bounding box being sampled.
			// Promote that region to be the new backbuffer.
			if ((state & (1 << STATE_BIT_PERSPECTIVE)) != 0)
			{
				VertexAttribute &attr0 = render_pass.attributes[3 * prim + 0];
				VertexAttribute &attr1 = render_pass.attributes[3 * prim + 1];

				// The region to promote is read off these coordinates,
				// so a Q they cannot be computed from means there is no
				// region to promote, not a region at whatever the host
				// happens to make of an infinity.
				if (!pgs_q_is_usable(attr0.q) || !pgs_q_is_usable(attr1.q))
				{
					is_valid_blit = false;
					break;
				}

				constexpr float rounding_epsilon = 1.0f / 1024.0f;
				const vec4 &tsz = rp.textures[tex_index].info.sizes;
				uv0 = ivec2{ pgs_f32_to_i32_sat((attr0.st.x / attr0.q) * tsz.x + rounding_epsilon),
				             pgs_f32_to_i32_sat((attr0.st.y / attr0.q) * tsz.y + rounding_epsilon) };
				uv1 = ivec2{ pgs_f32_to_i32_sat((attr1.st.x / attr1.q) * tsz.x + rounding_epsilon),
				             pgs_f32_to_i32_sat((attr1.st.y / attr1.q) * tsz.y + rounding_epsilon) };
			}
			else
			{
				uv0 = ivec2{ int32_t(render_pass.attributes[3 * prim + 0].uv.x) >> PGS_SUBPIXEL_BITS,
				             int32_t(render_pass.attributes[3 * prim + 0].uv.y) >> PGS_SUBPIXEL_BITS };
				uv1 = ivec2{ int32_t(render_pass.attributes[3 * prim + 1].uv.x) >> PGS_SUBPIXEL_BITS,
				             int32_t(render_pass.attributes[3 * prim + 1].uv.y) >> PGS_SUBPIXEL_BITS };
			}

			pgs_pair_min2(&lo, &uv0, &lo);
			pgs_pair_min2(&lo, &uv1, &lo);
			pgs_pair_max2(&hi, &uv0, &hi);
			pgs_pair_max2(&hi, &uv1, &hi);
		}

		if (!is_valid_blit)
			continue;

		const Vulkan::Image &img = render_pass.tex_infos[promoted_tex_index].view->get_image();

		// For purposes of promoting frame to field rendering more gracefully, assume
		// that any field based blit should round the blit rect to something reasonable.
		// Assume that if the height is close enough to these standard progressive heights, we should snap to that.
		// Crude heuristic, but it's very hard to deduce frame to field blending without making some assumptions.
		if (lo.y <= 2)
			lo.y = 0;

		static const int snapped_heights[] = { 224 * 2, 240 * 2, 256 * 2, 288 * 2 };

		if (lo.y == 0)
		{
			for (int snapped_height : snapped_heights)
			{
				if (std::abs(hi.y - snapped_height) <= 2)
				{
					hi.y = snapped_height;
					break;
				}
			}
		}

		{
			const ivec2 img_lo = { 0, 0 };
			const ivec2 img_hi = { int32_t(img.get_width()), int32_t(img.get_height()) };
			pgs_pair_clamp(&img_lo, &img_hi, &lo, &lo);
			pgs_pair_clamp(&img_lo, &img_hi, &hi, &hi);
		}

		// Assume bottom-right rules leading to rounding down here.
		// Missing a pixel is better than including too many pixels since it may contain garbage.

		ivec2 extent = { hi.x - lo.x, hi.y - lo.y };
		if (extent.x > 0 && extent.y > 0)
		{
			// The cached texture has been recycled, so need to make a copy of it for later scanout.
			// We don't know yet if we need to resolve the multisamples, so just copy all samples as-is.
			// This should happen at most once per frame, so it's not a big deal.
			promoted->img = renderer.copy_cached_texture(
					img, VkRect2D{{lo.x, lo.y}, {uint32_t(extent.x), uint32_t(extent.y)}});
		}
	}
}

void GSInterface::register_backbuffer_promotion_fbp(uint32_t fbp)
{
	for (uint32_t i = 0; i < num_promoted_backbuffers; i++)
	{
		if (promoted_backbuffers[i].FBP == fbp)
		{
			if (i)
			{
				PromotedBackbuffer tmp = std::move(promoted_backbuffers[i]);
				for (uint32_t j = i; j; j--)
					promoted_backbuffers[j] = std::move(promoted_backbuffers[j - 1]);
				promoted_backbuffers[0] = std::move(tmp);
			}
			return;
		}
	}

	if (num_promoted_backbuffers == MaxPromotedBackbuffers)
		num_promoted_backbuffers--;
	for (uint32_t j = num_promoted_backbuffers; j; j--)
		promoted_backbuffers[j] = std::move(promoted_backbuffers[j - 1]);
	promoted_backbuffers[0] = {};
	promoted_backbuffers[0].FBP = fbp;
	num_promoted_backbuffers++;
}

ScanoutResult GSInterface::vsync(const VSyncInfo &info_)
{
	VSyncInfo info = info_;
	uint32_t ffmd = priv_registers.smode2.FFMD;

	// Somewhat of a hack to avoid having to turn off force_progressive manually.
	if (state_tracker.has_complex_scanmsk_timeout)
	{
		info.force_progressive = false;
		// If the game stops using complex scanmasks, eventually flip back to normal operation.
		state_tracker.has_complex_scanmsk_timeout--;
	}

	const Vulkan::Image *promoted1 = nullptr;
	const Vulkan::Image *promoted2 = nullptr;
	if (priv_registers.pmode.EN1)
	{
		PromotedBackbuffer *promoted = find_promoted_backbuffer(priv_registers.dispfb1.page(vram_size));
		promoted1 = promoted ? promoted->img.get() : nullptr;
	}

	if (priv_registers.pmode.EN2)
	{
		PromotedBackbuffer *promoted = find_promoted_backbuffer(priv_registers.dispfb2.page(vram_size));
		promoted2 = promoted ? promoted->img.get() : nullptr;
	}

	// If the promoted buffer looks like it was downsampled from a full frame, we can patch away FFMD
	// and avoid unnecessary deinterlacing, also avoids doing field-adaptive rendering by mistake,
	// since the game is clearly not actually field rendered.
	if ((promoted1 && promoted1->get_height() > 350) ||
	    (promoted2 && promoted2->get_height() > 350))
	{
		priv_registers.smode2.FFMD = 0;
	}

	// If the game is field rendered, and we want high-res scanout,
	// snap to field resolution rather than native pixels.
	// Ideally we should be able to achieve a "perfect" deinterlacer this way,
	// since we can jitter a full pixel rather than half pixel.
	render_pass.field_aware_rendering = info.high_resolution_scanout &&
	                                    sampling_rate_y_log2 &&
	                                    priv_registers.smode2.FFMD &&
	                                    priv_registers.smode2.INT &&
	                                    priv_registers.smode1.CMOD != SMODE1Bits::CMOD_PROGRESSIVE;
	if (info.fields_shown_whole && sampling_rate_y_log2 && !priv_registers.smode2.INT)
		render_pass.field_aware_rendering = true;

	renderer.set_field_aware_super_sampling(render_pass.field_aware_rendering);


	ScanoutResult result = renderer.vsync(priv_registers, info,
	                             sampling_rate_x_log2, sampling_rate_y_log2,
								 promoted1, promoted2);

	if (hacks.backbuffer_promotion && result.image)
	{
		if (priv_registers.pmode.EN1)
			register_backbuffer_promotion_fbp(priv_registers.dispfb1.page(vram_size));
		if (priv_registers.pmode.EN2)
			register_backbuffer_promotion_fbp(priv_registers.dispfb2.page(vram_size));
	}

	// Restore FFMD state.
	priv_registers.smode2.FFMD = ffmd;
	return result;
}

}
