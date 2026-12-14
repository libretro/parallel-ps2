// The render pass's tiling and per-instance sampling as flush_render_pass
// had them at 6ac149a68 (write_mask_is_16bit_channel_slice with them), with
// the render pass, its instances and the interface's sampling state as
// stand-ins. The reference pgs_pass_tiling_equiv checks pgs_util.c
// against.
#pragma once
#include <stdint.h>
#include <assert.h>
#include <algorithm>
#include "common.h"

namespace pgs_pass_tiling_reference
{
typedef uint64_t VkDeviceSize;
struct Instance
{
	ivec4 bb;
	Reg64<FRAMEBits> frame;
	Reg64<ZBUFBits> zbuf;
	uint32_t color_write_mask;
	bool z_sensitive, z_write, z_feedback, has_channel_shuffle;
};
struct RenderPassState
{
	typedef pgs_pass_tiling_reference::Instance Instance;
	Instance instances[32];
	uint32_t num_instances;
	bool field_aware_rendering;
	bool tex_infos_has_super_samples;
};
struct PassInstance
{
	uint32_t sampling_rate_x_log2, sampling_rate_y_log2;
	bool channel_shuffle;
};
struct RenderPass
{
	uint32_t num_instances, num_primitives, coarse_tile_size_log2;
};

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


static uint32_t coarse_tile_size_log2(RenderPassState &render_pass, uint32_t num_primitives,
                                      uint32_t sampling_rate_y_log2, uint32_t &num_instances)
{
	RenderPass rp = {};
	rp.num_primitives = num_primitives;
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


	num_instances = rp.num_instances;
	return rp.coarse_tile_size_log2;
}

static void instance_sampling(const RenderPassState &render_pass, const Instance &inst, PassInstance &pass,
                              uint32_t sampling_rate_x_log2, uint32_t sampling_rate_y_log2,
                              bool super_sampled_textures, uint32_t vram_size)
{
	pass.sampling_rate_x_log2 = sampling_rate_x_log2;
	pass.sampling_rate_y_log2 = sampling_rate_y_log2;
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

}
}
