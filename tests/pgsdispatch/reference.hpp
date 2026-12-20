/* GSRenderer's dispatch_triangle_setup, dispatch_single_sample_heuristic,
 * set_hierarchical_binning_subgroup_config, dispatch_binning and
 * dispatch_cache_read_only_depth, from git (before pgs_dispatch.c), on a
 * stand-in for the renderer and its command buffer; the registers read
 * through the old Reg64 bitfields. */
#pragma once
#include "vulkan_headers.h"
#include <algorithm>
#include <stdio.h>
#include "gs_registers.hpp"
#include "pgs_util.h"
#include "pgs_scanout.h"
#include "pgs_render_pass.h"
#include "cmdbuf.h"
#include "command_record.h"
#include "buffer_create.h"
#include "pipeline_build.h"

namespace Old
{
using namespace ParallelGS;

/* the command buffer's methods the passes used, onto the same C */
struct Cmd
{
	granite_cmdbuf *c;
	void push_constants(const void *d, VkDeviceSize o, VkDeviceSize r) { granite_cmdbuf_push_constants(c, d, o, r); }
	void enable_subgroup_size_control(bool v) { granite_cmdbuf_enable_subgroup_size_control(c, v); }
	void set_program(granite_program *p) { granite_cmdbuf_set_program(c, p); }
	void set_specialization_constant_mask(uint32_t m) { granite_cmdbuf_set_spec_constant_mask(c, m); }
	template <typename T> void set_specialization_constant(unsigned i, const T &v)
	{
		uint32_t bits;
		static_assert(sizeof(T) == 4, "32-bit");
		memcpy(&bits, &v, 4);
		granite_cmdbuf_set_spec_constant(c, i, bits);
	}
	void set_specialization_constant(unsigned i, bool v) { set_specialization_constant(i, uint32_t(v)); }
	void set_subgroup_size_log2(bool f, uint8_t lo, uint8_t hi) { granite_cmdbuf_set_subgroup_size_log2(c, f, lo, hi); }
	void dispatch(uint32_t x, uint32_t y, uint32_t z) { granite_cmdbuf_dispatch(c, x, y, z); }
	void dispatch_indirect(VkBuffer b, VkDeviceSize o) { granite_cmdbuf_dispatch_indirect(c, b, o); }
	void begin_region(const char *n) { granite_cmdbuf_begin_region(c, n, nullptr); }
	void end_region() { granite_cmdbuf_end_region(c); }
	void insert_label(const char *n, const float *col) { granite_cmdbuf_insert_label(c, n, col); }
	void barrier(VkPipelineStageFlags2 a, VkAccessFlags2 b, VkPipelineStageFlags2 cc, VkAccessFlags2 d)
	{
		granite_cmdbuf_barrier(c, a, b, cc, d);
	}
	void copy_buffer(VkBuffer dst, VkDeviceSize doff, VkBuffer src, VkDeviceSize soff, VkDeviceSize size)
	{
		granite_cmd_copy_buffer(c->table, c->cmd, dst, doff, src, soff, size);
	}
};

static constexpr float LabelColor[] = { 1.0f, 0.8f, 0.8f, 1.0f };

/* the renderer's members the passes read */
struct Renderer
{
	bool bound_texture_has_array, field_aware_super_sampling, super_sampled_copies_only, debug_markers;
	const PrimitiveAttribute *prim;
	const VertexPosition *pos;
	const VertexAttribute *attr;
	const granite_subgroup_caps *caps;
	uint32_t subgroup_size, max_wg_x, max_invocations, vram_size;
	VkBuffer gpu;
	VkDeviceSize gpu_size;
	granite_program *triangle_setup_program, *single_sample_program, *binning_program;
	VkBuffer indirect;
	VkDeviceSize indirect_offset;

	static uint32_t zpsm(const pgs_render_pass_instance &inst)
	{
		Reg64<ZBUFBits> z(inst.fb.zbuf);
		return z.desc.PSM;
	}
	bool instance_might_field_render(const pgs_render_pass &rp, uint32_t instance) const
	{
		return pgs_instance_might_field_render(rp.instances[instance].base_y, rp.instances[instance].coarse_tiles_height,
		                                       rp.coarse_tile_size_log2);
	}
	bool render_pass_instance_is_deduced_blur(const pgs_render_pass &rp, uint32_t instance) const
	{
		return pgs_instance_is_deduced_blur(prim, pos, attr, rp.num_primitives, instance) != 0;
	}
	bool supports_subgroup_size_log2(bool full, uint8_t lo, uint8_t hi) const
	{
		return granite_subgroup_size_supported(caps, full, lo, hi, VK_SHADER_STAGE_COMPUTE_BIT) != 0;
	}
	uint32_t get_target_hierarchical_binning(uint32_t num_primitives, uint32_t w, uint32_t h) const
	{
		return pgs_hierarchical_binning(num_primitives, w, h, subgroup_size, max_invocations);
	}

	void dispatch_triangle_setup(Cmd &cmd, const pgs_render_pass &rp, uint32_t *opaque_fbmasks)
	{
		struct Push
		{
			uint32_t num_primitives;
			uint32_t z_shift_to_bucket;
			uint32_t rp_is_blur_mask;
		} push = {};

		push.num_primitives = rp.num_primitives;
		uint32_t sampling_rate_x_log2 = 0;
		uint32_t sampling_rate_y_log2 = 0;
		bool allow_field_render = false;

		for (uint32_t i = 0; i < rp.num_instances; i++)
		{
			const pgs_render_pass_instance &inst = rp.instances[i];
			opaque_fbmasks[i] = inst.opaque_fbmask;
			uint32_t depth_psm = inst.z_sensitive ? (zpsm(inst) | ZBUFBits::PSM_MSB) : PSMZ24;
			switch (depth_psm)
			{
			case PSMZ16S:
			case PSMZ16:
				push.z_shift_to_bucket |= 1 << (4 * i);
				break;
			case PSMZ24:
				push.z_shift_to_bucket |= 2 << (4 * i);
				break;
			case PSMZ32:
				push.z_shift_to_bucket |= 3 << (4 * i);
				break;
			default:
				break;
			}
			sampling_rate_x_log2 = std::max<uint32_t>(sampling_rate_x_log2, inst.sampling_rate_x_log2);
			sampling_rate_y_log2 = std::max<uint32_t>(sampling_rate_y_log2, inst.sampling_rate_y_log2);
			if (bound_texture_has_array && render_pass_instance_is_deduced_blur(rp, i))
			{
				push.rp_is_blur_mask |= 1u << i;
				if (debug_markers)
				{
					char label[256];
					snprintf(label, sizeof(label), "Instance %u, deduced blur kernel", i);
					cmd.insert_label(label, LabelColor);
				}
			}
			if (field_aware_super_sampling && instance_might_field_render(rp, i))
				allow_field_render = true;
		}

		cmd.push_constants(&push, 0, sizeof(push));
		cmd.enable_subgroup_size_control(false);
		cmd.set_program(triangle_setup_program);
		cmd.set_specialization_constant_mask(0x1f);
		cmd.set_specialization_constant(0, sampling_rate_x_log2);
		cmd.set_specialization_constant(1, sampling_rate_y_log2);
		cmd.set_specialization_constant(2, bound_texture_has_array);
		cmd.set_specialization_constant(3, bound_texture_has_array && allow_field_render);
		cmd.set_specialization_constant(4, bound_texture_has_array && super_sampled_copies_only);
		cmd.dispatch((rp.num_primitives + 63) / 64, 1, 1);
	}

	void dispatch_single_sample_heuristic(Cmd &cmd, const pgs_render_pass &rp)
	{
		cmd.enable_subgroup_size_control(false);
		cmd.set_specialization_constant_mask(1);
		cmd.set_program(single_sample_program);
		cmd.set_specialization_constant(0, std::min<uint32_t>(512u, max_wg_x));

		struct Push
		{
			uint32_t num_primitives;
			uint32_t z_shift_bucket;
			uint32_t z_shift;
			uint32_t z_max;
			uint32_t instance;
		} push = {};

		push.num_primitives = rp.num_primitives;
		for (uint32_t i = 0; i < rp.num_instances; i++)
		{
			const pgs_render_pass_instance &inst = rp.instances[i];
			push.instance = i;
			if (inst.sampling_rate_y_log2 == 0)
				continue;
			uint32_t depth_psm = inst.z_sensitive ? (zpsm(inst) | ZBUFBits::PSM_MSB) : PSMZ24;
			switch (depth_psm)
			{
			case PSMZ16S:
			case PSMZ16:
				push.z_shift_bucket = 8;
				push.z_shift = 0;
				push.z_max = 0xffffu;
				break;
			case PSMZ24:
				push.z_shift_bucket = 16;
				push.z_shift = 0;
				push.z_max = 0xffffffu;
				break;
			case PSMZ32:
				push.z_shift_bucket = 16;
				push.z_shift = 8;
				push.z_max = UINT32_MAX;
				break;
			default:
				break;
			}
			cmd.push_constants(&push, 0, sizeof(push));
			cmd.dispatch_indirect(indirect, indirect_offset);
		}
		cmd.set_specialization_constant_mask(0);
	}

	void set_hierarchical_binning_subgroup_config(Cmd &cmd, uint32_t hier_factor) const
	{
		const bool is_hierarchical = hier_factor != 1;
		uint32_t size_log2 = is_hierarchical ? 5 : 6;
		while (size_log2 >= 2)
		{
			if (supports_subgroup_size_log2(true, size_log2, size_log2))
			{
				cmd.set_subgroup_size_log2(true, size_log2, size_log2);
				uint32_t wg_size = std::min<uint32_t>(subgroup_size, 1u << size_log2);
				cmd.set_specialization_constant(0, wg_size * hier_factor * hier_factor);
				return;
			}
			size_log2--;
		}
		cmd.set_subgroup_size_log2(true, 2, 7);
		cmd.set_specialization_constant(0, subgroup_size * hier_factor * hier_factor);
	}

	void dispatch_binning(Cmd &cmd, const pgs_render_pass &rp, uint32_t instance, uint32_t base_primitive,
	                      uint32_t num_primitives)
	{
		const pgs_render_pass_instance &inst = rp.instances[instance];
		uint32_t hier_binning = get_target_hierarchical_binning(num_primitives, inst.coarse_tiles_width,
		                                                        inst.coarse_tiles_height);
		cmd.enable_subgroup_size_control(true);
		cmd.set_specialization_constant_mask(0x1f);
		cmd.set_specialization_constant(1, 0u);
		cmd.set_specialization_constant(2, uint32_t(inst.sampling_rate_y_log2 != 0));
		cmd.set_specialization_constant(3, hier_binning);
		cmd.set_specialization_constant(4, pgs_binning_shared_1024(hier_binning, num_primitives));
		const uint32_t blend_demote = pgs_binning_blend_demote(rp.allow_blend_demote, rp.states, rp.num_states);
		set_hierarchical_binning_subgroup_config(cmd, hier_binning);
		struct Push
		{
			uint32_t base_x, base_y;
			uint32_t base_primitive;
			uint32_t instance;
			uint32_t end_primitives;
			uint32_t num_samples;
			uint32_t force_super_sample;
			uint32_t allow_blend_demote;
		} push = {
			inst.base_x, inst.base_y,
			base_primitive, instance, base_primitive + num_primitives,
			1u << (inst.sampling_rate_x_log2 + inst.sampling_rate_y_log2),
			uint32_t(field_aware_super_sampling && instance_might_field_render(rp, instance)),
			blend_demote,
		};
		cmd.push_constants(&push, 0, sizeof(push));
		cmd.set_program(binning_program);
		uint32_t tiles_x = pgs_align_coarse_tiles(inst.coarse_tiles_width, hier_binning) / hier_binning;
		uint32_t tiles_y = pgs_align_coarse_tiles(inst.coarse_tiles_height, hier_binning) / hier_binning;
		cmd.dispatch(tiles_x, tiles_y, 1);
		cmd.enable_subgroup_size_control(false);
		cmd.set_specialization_constant_mask(0);
	}

	void dispatch_cache_read_only_depth(Cmd &cmd, const pgs_render_pass &rp, uint32_t depth_psm, uint32_t instance)
	{
		const pgs_render_pass_instance &inst = rp.instances[instance];
		Reg64<ZBUFBits> z(inst.fb.zbuf);
		Reg64<FRAMEBits> frame(inst.fb.frame);
		pgs_page_rect z_rect = pgs_compute_page_rect(z.desc.page(vram_size) * PGS_BLOCKS_PER_PAGE,
		                                inst.base_x, inst.base_y, inst.coarse_tiles_width << rp.coarse_tile_size_log2,
		                                inst.coarse_tiles_height << rp.coarse_tile_size_log2, frame.desc.FBW,
		                                depth_psm);
		uint32_t num_vram_slices = 1;
		uint32_t sample_rate_log2 = inst.sampling_rate_y_log2 + inst.sampling_rate_x_log2;
		if (sample_rate_log2 > 0)
			num_vram_slices = 2u + (1u << sample_rate_log2);
		VkDeviceSize read_only_offset = gpu_size / 2;

		cmd.begin_region("depth-read-only-cache");
		cmd.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_READ_BIT);
		{
			pgs_range_merger merger;
			VkDeviceSize offset, range;
			uint32_t x, y, slice, page_index, page_offset;
			const uint32_t pages = z_rect.page_width * z_rect.page_height;
			uint32_t p;
			bool more;
			pgs_range_merger_init(&merger);
			for (p = 0; p <= pages; p++)
			{
				if (p < pages)
				{
					y = p / z_rect.page_width;
					x = p % z_rect.page_width;
					page_index = z_rect.base_page + y * z_rect.page_stride + x;
					page_offset = (page_index * PGS_PAGE_ALIGNMENT_BYTES) & (vram_size - 1);
					more = pgs_range_merger_push(&merger, page_offset, PGS_PAGE_ALIGNMENT_BYTES, &offset, &range);
				}
				else
					more = pgs_range_merger_flush(&merger, &offset, &range);
				if (!more)
					continue;
				for (slice = 0; slice < num_vram_slices; slice++)
					cmd.copy_buffer(gpu, vram_size * slice + offset + read_only_offset, gpu, vram_size * slice + offset,
					                range);
			}
		}
		cmd.barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		            VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
		cmd.end_region();
	}
};
}
