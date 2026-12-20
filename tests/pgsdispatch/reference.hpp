/* GSRenderer's dispatch_triangle_setup, dispatch_single_sample_heuristic,
 * set_hierarchical_binning_subgroup_config, dispatch_binning and
 * dispatch_cache_read_only_depth, and dispatch_shading (with its
 * dispatch_shading_commands, dispatch_read_aliased_depth_passes,
 * dispatch_shading_indirect and use_dynamic_shading) and emit_copy_vram,
 * from git (before pgs_dispatch.c), on a stand-in for the renderer and
 * its command buffer; the registers read through the old Reg64
 * bitfields, the transfer registers through their old structs. */
#pragma once
#include "vulkan_headers.h"
#include <algorithm>
#include <stdio.h>
#include <climits>
#include <cassert>
#include <vector>
#include "gs_registers.hpp"
#include "pgs_util.h"
#include "pgs_scanout.h"
#include "pgs_render_pass.h"
#include "pgs_backbuffer.h"
#include "pgs_dispatch.h"
#include "shaders/swizzle_utils.h"
#include "cmdbuf.h"
#include "command_record.h"
#include "buffer_create.h"
#include "pipeline_build.h"

namespace Old
{
using namespace ParallelGS;

/* the transfer registers as gs_registers.hpp had them */
#define OLD_FIELD32(name, bits) uint32_t name : bits
#define OLD_PAD32(b) uint32_t : b
struct BITBLTBUFBits
{
	OLD_FIELD32(SBP, 14); OLD_PAD32(2); OLD_FIELD32(SBW, 6); OLD_PAD32(2); OLD_FIELD32(SPSM, 6); OLD_PAD32(2);
	OLD_FIELD32(DBP, 14); OLD_PAD32(2); OLD_FIELD32(DBW, 6); OLD_PAD32(2); OLD_FIELD32(DPSM, 6); OLD_PAD32(2);
};
struct TRXDIRBits { OLD_FIELD32(XDIR, 2); OLD_PAD32(30); OLD_PAD32(32); };
struct TRXPOSBits
{
	OLD_FIELD32(SSAX, 11); OLD_PAD32(5); OLD_FIELD32(SSAY, 11); OLD_PAD32(5);
	OLD_FIELD32(DSAX, 11); OLD_PAD32(5); OLD_FIELD32(DSAY, 11); OLD_FIELD32(DIR, 2); OLD_PAD32(3);
};
struct TRXREGBits { OLD_FIELD32(RRW, 12); OLD_PAD32(20); OLD_FIELD32(RRH, 12); OLD_PAD32(20); };
struct CopyDescriptor
{
	Reg64<BITBLTBUFBits> bitbltbuf;
	Reg64<TRXPOSBits> trxpos;
	Reg64<TRXREGBits> trxreg;
	Reg64<TRXDIRBits> trxdir;
	const void *host_data;
	size_t host_data_size;
	size_t host_data_size_offset;
	size_t host_data_size_required;
	bool needs_shadow_vram;
};

static const char *psm_to_str(uint32_t psm)
{
	switch (psm)
	{
	case PSMCT32: return "PSMCT32";
	case PSMCT24: return "PSMCT24";
	case PSMCT16: return "PSMCT16";
	case PSMCT16S: return "PSMCT16S";
	case PSMT8: return "PSMT8";
	case PSMT4: return "PSMT4";
	case PSMT8H: return "PSMT8H";
	case PSMT4HL: return "PSMT4HL";
	case PSMT4HH: return "PSMT4HH";
	case PSMZ32: return "PSMTZ32";
	case PSMZ24: return "PSMTZ24";
	case PSMZ16: return "PSMTZ16";
	case PSMZ16S: return "PSMTZ16S";
	default: return "?";
	}
}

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
	uint32_t get_specialization_constant_mask() const
	{
		return c->pipeline_state.potential_static_state.spec_constant_mask;
	}
	uint32_t get_specialization_constant(unsigned i) const
	{
		return c->pipeline_state.potential_static_state.spec_constants[i];
	}
	granite_program *get_program() const { return c->pipeline_state.program; }
	void set_storage_buffer(unsigned set, unsigned binding, const granite_buffer_handle &b)
	{
		set_storage_buffer(set, binding, b, 0, b.state.info.size);
	}
	void set_storage_buffer(unsigned set, unsigned binding, const granite_buffer_handle &b, VkDeviceSize o,
	                        VkDeviceSize r)
	{
		granite_cmdbuf_set_buffer(c, set, binding, b.state.buffer, b.cookie, o, r);
	}
	template <typename T> T *allocate_typed_constant_data(unsigned set, unsigned binding, unsigned count)
	{
		return static_cast<T *>(granite_cmdbuf_allocate_constant_data(c, set, binding, count * sizeof(T)));
	}
	void dispatch_indirect(const granite_buffer_handle &b, VkDeviceSize o) { dispatch_indirect(b.state.buffer, o); }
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
	/* shading and copies */
	bool variant_running, use_bda;
	granite_program *ubershader_program, *ubershader_dynamic, *vram_copy_program;
	const granite_buffer_handle *gpu_handle, *vram_copy_atomics, *vram_copy_payloads;
	struct Scratch { const granite_buffer_handle *buffer; VkDeviceSize offset; };
	Scratch work_list_single_sample, work_list_super_sample;
	struct CopyDescriptorPayload { CopyDescriptor copy; const granite_buffer_handle *alloc_buffer; };
	std::vector<CopyDescriptorPayload> pending_copies;
	uint64_t dynamic_dispatches, dynamic_copies;
	int (*fake_variant_missing)(granite_cmdbuf *, int);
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

	bool can_potentially_super_sample() const { return gpu_size > VkDeviceSize(vram_size) * 2; }
	bool variant_missing(Cmd &cmd, bool record) { return fake_variant_missing(cmd.c, record) != 0; }
	template <typename... Args>
	void insert_label(Cmd &cmd, const char *fmt, Args... args)
	{
		char label[256];
		if (!debug_markers)
			return;
		snprintf(label, sizeof(label), fmt, args...);
		cmd.insert_label(label, LabelColor);
	}

	bool use_dynamic_shading(Cmd &cmd)
	{
		ShadingVariant variant;

		if (!variant_running || cmd.get_program() != ubershader_program)
			return false;
		if (!variant_missing(cmd, false))
			return false;

		variant.fb_fmt        = cmd.get_specialization_constant(2);
		variant.zb_fmt        = cmd.get_specialization_constant(3);
		variant.flags         = cmd.get_specialization_constant(5);
		variant.feedback_psm  = cmd.get_specialization_constant(6);
		variant.feedback_cpsm = cmd.get_specialization_constant(7);
		cmd.set_program(ubershader_dynamic);
		cmd.set_specialization_constant_mask(PGS_DYNAMIC_SPEC_MASK);
		cmd.push_constants(&variant, sizeof(ShadingDescriptor), sizeof(variant));
		dynamic_dispatches++;
		return true;
	}

	void dispatch_shading_indirect(Cmd &cmd, const granite_buffer_handle &buffer, VkDeviceSize offset)
	{
		const uint32_t mask = cmd.get_specialization_constant_mask();
		if (use_dynamic_shading(cmd))
		{
			cmd.dispatch_indirect(buffer, offset);
			cmd.set_program(ubershader_program);
			cmd.set_specialization_constant_mask(mask);
		}
		else
			cmd.dispatch_indirect(buffer, offset);
	}

	void dispatch_shading_commands(
			Cmd &cmd, const pgs_render_pass &rp, uint32_t instance,
			bool post_barrier, uint32_t base_primitive, uint32_t num_primitives)
	{
		const pgs_render_pass_instance &inst = rp.instances[instance];

		(void)base_primitive;
		if (!num_primitives)
			return;

		if (inst.sampling_rate_y_log2 != 0)
		{
			cmd.set_specialization_constant(0, uint32_t(inst.sampling_rate_x_log2));
			cmd.set_specialization_constant(1, uint32_t(inst.sampling_rate_y_log2));
			cmd.set_storage_buffer(DESCRIPTOR_SET_WORKGROUP_LIST, 0,
			                       *work_list_super_sample.buffer, work_list_super_sample.offset + 256, VK_WHOLE_SIZE);
			dispatch_shading_indirect(cmd, *work_list_super_sample.buffer, work_list_super_sample.offset);
		}

		cmd.set_specialization_constant(0, 0u);
		cmd.set_specialization_constant(1, 0u);
		cmd.set_storage_buffer(DESCRIPTOR_SET_WORKGROUP_LIST, 0,
		                       *work_list_single_sample.buffer, work_list_single_sample.offset + 256,
		                       VK_WHOLE_SIZE);
		dispatch_shading_indirect(cmd, *work_list_single_sample.buffer, work_list_single_sample.offset);

		if (post_barrier)
		{
			cmd.barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
			            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
			            VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
		}
	}

	void dispatch_read_aliased_depth_passes(Cmd &cmd, const pgs_render_pass &rp,
	                                        uint32_t instance, uint32_t depth_psm,
	                                        ShadingDescriptor &push,
	                                        uint32_t base_primitive,
	                                        uint32_t next_lo_index, uint32_t num_primitives)
	{
		ivec4 bb = ivec4{ INT_MAX, INT_MAX, INT_MIN, INT_MIN };

		uint32_t half_gpu_size = uint32_t(gpu_size / 2);
		if (get_bits_per_pixel(depth_psm) == 16)
			push.fb_index_depth_offset = half_gpu_size / sizeof(uint16_t);
		else
			push.fb_index_depth_offset = half_gpu_size / sizeof(uint32_t);

		for (uint32_t i = next_lo_index; i < num_primitives; i++)
		{
			const uint32_t &state = prim[base_primitive + i].state;
			uint32_t prim_instance = (state >> STATE_VERTEX_RENDER_PASS_INSTANCE_OFFSET) &
			                         ((1u << STATE_VERTEX_RENDER_PASS_INSTANCE_COUNT) - 1u);

			if (instance != prim_instance || (state & (1u << STATE_BIT_SPRITE)) == 0)
				continue;

			const i16vec4 &prim_bb = prim[base_primitive + i].bb;

			ivec4 hazard_bb = ivec4{std::max<int>(bb.x, prim_bb.x),
			                       std::max<int>(bb.y, prim_bb.y),
			                       std::min<int>(bb.z, prim_bb.z),
			                       std::min<int>(bb.w, prim_bb.w) };

			bool overlap = hazard_bb.x <= hazard_bb.z && hazard_bb.y <= hazard_bb.w &&
			               (state & ((1u << STATE_BIT_Z_TEST) | (1u << STATE_BIT_Z_WRITE))) != 0;

			if (overlap)
			{
				push.lo_primitive_index = base_primitive + next_lo_index;
				push.hi_primitive_index = base_primitive + i - 1;
				cmd.push_constants(&push, 0, sizeof(push));
				dispatch_cache_read_only_depth(cmd, rp, depth_psm, instance);
				dispatch_shading_commands(cmd, rp, instance, true,
				                          push.lo_primitive_index,
				                          push.hi_primitive_index - push.lo_primitive_index + 1);

				next_lo_index = i;
				overlap = false;
				bb = ivec4{ prim_bb.x, prim_bb.y, prim_bb.z, prim_bb.w };
			}
			else
			{
				bb = ivec4{std::min<int>(bb.x, prim_bb.x),
				           std::min<int>(bb.y, prim_bb.y),
				           std::max<int>(bb.z, prim_bb.z),
				           std::max<int>(bb.w, prim_bb.w) };
			}
		}

		if (next_lo_index < num_primitives)
		{
			push.lo_primitive_index = base_primitive + next_lo_index;
			push.hi_primitive_index = UINT32_MAX;
			cmd.push_constants(&push, 0, sizeof(push));
			dispatch_cache_read_only_depth(cmd, rp, depth_psm, instance);
			dispatch_shading_commands(cmd, rp, instance, false, push.lo_primitive_index,
			                          (num_primitives + base_primitive) - push.lo_primitive_index);
		}
	}

	void dispatch_shading(Cmd &cmd, const pgs_render_pass &rp, uint32_t instance,
	                      uint32_t base_primitive, uint32_t num_primitives)
	{
		cmd.begin_region("shading");
		const pgs_render_pass_instance &inst = rp.instances[instance];
		Reg64<FRAMEBits> frame(inst.fb.frame);
		Reg64<ZBUFBits> zbuf(inst.fb.zbuf);

		cmd.set_specialization_constant_mask(0xff);
		cmd.enable_subgroup_size_control(true);

		uint32_t minimum_subgroup_size_log2 = inst.sampling_rate_x_log2 + inst.sampling_rate_y_log2;

		if (supports_subgroup_size_log2(true, 6, 6))
			cmd.set_subgroup_size_log2(true, 6, 6);
		else if (supports_subgroup_size_log2(true, minimum_subgroup_size_log2, 6))
			cmd.set_subgroup_size_log2(true, minimum_subgroup_size_log2, 6);

		uint32_t color_psm = frame.desc.PSM;
		uint32_t depth_psm = zbuf.desc.PSM | ZBUFBits::PSM_MSB;

		if (inst.z_sensitive)
			depth_psm = pgs_effective_z_psm(color_psm, depth_psm);

		cmd.set_specialization_constant(2, color_psm);
		cmd.set_specialization_constant(3, inst.z_sensitive ? depth_psm : UINT32_MAX);
		cmd.set_specialization_constant(4, vram_size - 1);

		bool fb_z_alias = inst.z_sensitive && frame.desc.page(vram_size) == zbuf.desc.page(vram_size);
		pgs_alias_scan scan = { UINT32_MAX, 0, 0, 0 };
		if (fb_z_alias)
			pgs_shading_alias_scan(prim + base_primitive, num_primitives, instance, &scan);
		const uint32_t first_primitive_index_z_sensitive = scan.first_z_sensitive;
		const uint32_t last_primitive_index_single_step = scan.last_single_step;
		const uint32_t last_primitive_index_z_sensitive = scan.last_z_sensitive;
		const bool single_primitive_step = scan.single_step != 0;

		if (rp.feedback_mode != PGS_RENDER_PASS_FEEDBACK_NONE)
		{
			cmd.set_specialization_constant(6, uint32_t(rp.feedback_texture_psm));
			cmd.set_specialization_constant(7, uint32_t(rp.feedback_texture_cpsm));
		}
		else
		{
			cmd.set_specialization_constant(6, 0u);
			cmd.set_specialization_constant(7, 0u);
		}

		const uint32_t variant_flags = pgs_shading_variant_flags(
				rp.has_aa1, rp.has_scanmsk, first_primitive_index_z_sensitive != UINT32_MAX,
				rp.feedback_mode == PGS_RENDER_PASS_FEEDBACK_NONE ? 0 :
				rp.feedback_mode == PGS_RENDER_PASS_FEEDBACK_DEPTH ? 2 : 1,
				can_potentially_super_sample(), bound_texture_has_array);
		cmd.set_specialization_constant(5, variant_flags);

		cmd.set_program(ubershader_program);
		ivec2 snap_raster_mask = ivec2{ -(1 << inst.sampling_rate_y_log2),
		                               -(1 << inst.sampling_rate_y_log2) };
		if (inst.sampling_rate_y_log2 && field_aware_super_sampling && instance_might_field_render(rp, instance))
			snap_raster_mask.y >>= 1;

		ShadingDescriptor push = {
			snap_raster_mask,
			uint32_t(inst.channel_shuffle && inst.sampling_rate_y_log2 != 0),
			base_primitive,
			base_primitive + num_primitives - 1,
			0,
		};

		if (fb_z_alias && first_primitive_index_z_sensitive != 0)
		{
			push.lo_primitive_index = base_primitive;
			push.hi_primitive_index = base_primitive + first_primitive_index_z_sensitive - 1;
			cmd.push_constants(&push, 0, sizeof(push));
			dispatch_shading_commands(cmd, rp, instance, true, push.lo_primitive_index, first_primitive_index_z_sensitive);
		}

		if (single_primitive_step)
		{
			for (uint32_t i = first_primitive_index_z_sensitive; i <= last_primitive_index_single_step; i++)
			{
				push.lo_primitive_index = base_primitive + i;
				push.hi_primitive_index = base_primitive + i;
				cmd.push_constants(&push, 0, sizeof(push));
				dispatch_shading_commands(cmd, rp, instance, true, push.lo_primitive_index, 1);
			}

			if (last_primitive_index_single_step + 1 < num_primitives)
			{
				if (last_primitive_index_z_sensitive > last_primitive_index_single_step)
				{
					dispatch_read_aliased_depth_passes(
							cmd, rp, instance, depth_psm, push,
							base_primitive, last_primitive_index_single_step + 1,
							num_primitives);
				}
				else
				{
					cmd.set_specialization_constant(3, UINT32_MAX);
					push.lo_primitive_index = base_primitive + last_primitive_index_single_step + 1;
					push.hi_primitive_index = UINT32_MAX;
					cmd.push_constants(&push, 0, sizeof(push));
					dispatch_shading_commands(cmd, rp, instance, false,
					                          push.lo_primitive_index,
					                          (base_primitive + num_primitives) - push.lo_primitive_index);
				}
			}
		}
		else if (fb_z_alias)
		{
			dispatch_read_aliased_depth_passes(
					cmd, rp, instance, depth_psm, push,
					base_primitive, first_primitive_index_z_sensitive, num_primitives);
		}
		else
		{
			cmd.push_constants(&push, 0, sizeof(push));
			dispatch_shading_commands(cmd, rp, instance, false, base_primitive, num_primitives);
		}

		cmd.end_region();
		cmd.enable_subgroup_size_control(false);
	}

	static uint32_t copy_pipeline_key(const CopyDescriptor &desc)
	{
		return pgs_copy_pipeline_key(desc.bitbltbuf.bits, desc.trxpos.bits, desc.trxreg.bits, desc.trxdir.bits);
	}
	static bool copy_is_fused_nibble(const CopyDescriptor &desc)
	{
		return pgs_copy_is_fused_nibble(desc.bitbltbuf.bits, desc.trxpos.bits, desc.trxreg.bits, desc.trxdir.bits) != 0;
	}
	const granite_buffer_handle *copy_source_buffer(const CopyDescriptorPayload &copy) const
	{
		return copy.copy.trxdir.desc.XDIR == HOST_TO_LOCAL ? copy.alloc_buffer : gpu_handle;
	}

	void emit_copy_vram(Cmd &cmd, const uint32_t *dispatch_order, uint32_t num_dispatches, bool prepare_only)
	{
		cmd.set_program(vram_copy_program);
		CopyDescriptor &base_desc = pending_copies[dispatch_order[0]].copy;

		bool is_fused_nibble = copy_is_fused_nibble(base_desc);
		const uint32_t workgroup_size = is_fused_nibble ? 32 : 64;

		const uint32_t spsm = base_desc.bitbltbuf.desc.SPSM;
		const uint32_t dpsm = base_desc.bitbltbuf.desc.DPSM;

		cmd.enable_subgroup_size_control(false);
		cmd.set_specialization_constant_mask(0x7f);
		cmd.set_specialization_constant(0, workgroup_size);
		cmd.set_specialization_constant(1, base_desc.trxdir.desc.XDIR == HOST_TO_LOCAL || prepare_only ? dpsm : spsm);
		cmd.set_specialization_constant(2, dpsm);
		cmd.set_specialization_constant(3, vram_size - 1);
		cmd.set_specialization_constant(4, uint32_t(base_desc.trxdir.desc.XDIR));
		cmd.set_specialization_constant(5, uint32_t(can_potentially_super_sample()));
		cmd.set_specialization_constant(6, uint32_t(prepare_only));
		if (!prepare_only && base_desc.trxdir.desc.XDIR == LOCAL_TO_LOCAL && spsm != dpsm &&
		    (!variant_running || variant_missing(cmd, true)))
		{
			cmd.set_specialization_constant(1, VRAM_COPY_SOURCE_DYNAMIC);
			dynamic_copies++;
		}

		cmd.set_storage_buffer(0, 0, *gpu_handle);
		cmd.set_storage_buffer(0, 1, *vram_copy_atomics);
		cmd.set_storage_buffer(0, 2, *vram_copy_payloads);
		if (!use_bda)
			cmd.set_storage_buffer(0, 5, *copy_source_buffer(pending_copies[dispatch_order[0]]));

		uint32_t max_wgs = 0;
		for (uint32_t i = 0; i < num_dispatches; i++)
			max_wgs += pgs_copy_workgroups(pending_copies[dispatch_order[i]].copy.trxreg.bits);

		constexpr uint32_t MaxWorkgroups = 4096;

		uvec4 *work_items = cmd.allocate_typed_constant_data<uvec4>(1, 0, std::min<uint32_t>(MaxWorkgroups, max_wgs));
		uint32_t num_wgs = 0;

		for (uint32_t i = 0; i < num_dispatches; i++)
		{
			CopyDescriptor &desc = pending_copies[dispatch_order[i]].copy;
			assert(copy_pipeline_key(desc) == copy_pipeline_key(base_desc));

			if (debug_markers)
			{
				if (base_desc.trxdir.desc.XDIR == HOST_TO_LOCAL)
				{
					insert_label(cmd, "VRAMUpload #%u - 0x%x - %s - %u x %u (stride %u) + (%u, %u)",
					             dispatch_order[i],
					             desc.bitbltbuf.desc.DBP * PGS_BLOCK_ALIGNMENT_BYTES,
					             psm_to_str(desc.bitbltbuf.desc.DPSM),
					             desc.trxreg.desc.RRW, desc.trxreg.desc.RRH,
					             desc.bitbltbuf.desc.DBW * PGS_BUFFER_WIDTH_SCALE,
					             desc.trxpos.desc.DSAX, desc.trxpos.desc.DSAY);

					if (desc.host_data_size < desc.host_data_size_required || desc.host_data_size_offset)
					{
						insert_label(cmd, "  Partial %zu / %zu + %zu",
						             desc.host_data_size, desc.host_data_size_required, desc.host_data_size_offset);
					}
				}
				else if (desc.trxdir.desc.XDIR == LOCAL_TO_LOCAL)
				{
					insert_label(cmd, "LocalCopyDst #%u - 0x%x - %s - %u x %u (stride %u) + (%u, %u)",
								 dispatch_order[i],
					             desc.bitbltbuf.desc.DBP * PGS_BLOCK_ALIGNMENT_BYTES,
					             psm_to_str(desc.bitbltbuf.desc.DPSM),
					             desc.trxreg.desc.RRW, desc.trxreg.desc.RRH,
					             desc.bitbltbuf.desc.DBW * PGS_BUFFER_WIDTH_SCALE,
					             desc.trxpos.desc.DSAX, desc.trxpos.desc.DSAY);

					insert_label(cmd, "LocalCopySrc #%u - 0x%x - %s - %u x %u (stride %u) + (%u, %u)",
					             dispatch_order[i],
					             desc.bitbltbuf.desc.SBP * PGS_BLOCK_ALIGNMENT_BYTES,
					             psm_to_str(desc.bitbltbuf.desc.SPSM),
					             desc.trxreg.desc.RRW, desc.trxreg.desc.RRH,
					             desc.bitbltbuf.desc.SBW * PGS_BUFFER_WIDTH_SCALE,
					             desc.trxpos.desc.SSAX, desc.trxpos.desc.SSAY);
				}
			}

			const uint32_t total = pgs_copy_workgroups(desc.trxreg.bits);
			uint32_t cursor = 0;
			while (cursor < total)
			{
				if (num_wgs == MaxWorkgroups)
				{
					cmd.dispatch(num_wgs, 1, 1);
					max_wgs -= num_wgs;
					work_items = cmd.allocate_typed_constant_data<uvec4>(1, 0, std::min<uint32_t>(MaxWorkgroups, max_wgs));
					num_wgs = 0;
				}
				num_wgs += pgs_copy_work_items(desc.trxreg.bits, dispatch_order[i], &cursor,
				                               &work_items[num_wgs].x, MaxWorkgroups - num_wgs);
			}
		}

		if (num_wgs)
			cmd.dispatch(num_wgs, 1, 1);
	}
};
}
