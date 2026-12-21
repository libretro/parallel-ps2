/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRenderer::flush_palette_upload as it was before pgs_clut_descriptors
 * and the CLUT batches (gs/gs_renderer.cpp, cut from git), on a stand-in
 * command buffer that logs the descriptors, push constants, dispatches,
 * barriers and labels. tests/pgs/pgs_clut_batch_equiv holds the C to it. */
#pragma once
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <string>
#include <vector>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"
#include "shaders/data_structures.h"
#include "shaders/swizzle_utils.h"

namespace RefClutBatch
{
using namespace ParallelGS;
static constexpr uint32_t CLUTInstances = 1024;
struct PaletteUploadDescriptor
{
	Reg64<TEX0Bits> tex0;
	Reg64<TEXCLUTBits> texclut;
	uint32_t csm2_x_bias;
	uint32_t csm2_x_offsets[4];
	uint32_t csm1_reference_base;
	uint32_t csm1_mask;
	uint32_t incoming_clut_instance;
};
struct Log
{
	std::vector<std::string> events;
	std::vector<CLUTDescriptor> descs;
	CLUTDescriptor *allocate(size_t n) { descs.assign(n, CLUTDescriptor()); memset(descs.data(), 0xcd, n * sizeof(CLUTDescriptor)); return descs.data(); }
	void add(const char *fmt, ...)
	{
		char buf[256];
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(buf, sizeof(buf), fmt, ap);
		va_end(ap);
		events.push_back(buf);
	}
};
struct Cmd
{
	Log *log;
	void enable_subgroup_size_control(bool) {}
	void set_program(int) {}
	void set_specialization_constant_mask(uint32_t) {}
	void set_specialization_constant(uint32_t, uint32_t) {}
	void set_storage_buffer(uint32_t, uint32_t, int) {}
	template <typename T> T *allocate_typed_constant_data(uint32_t, uint32_t, size_t n) { return log->allocate(n); }
	void begin_region(const char *) {}
	void end_region() {}
	void push_constants(const void *data, uint32_t, uint32_t size)
	{
		uint32_t w[3];
		memcpy(w, data, size);
		log->add("push %u %u %u", w[0], w[1], w[2]);
	}
	void dispatch(uint32_t, uint32_t, uint32_t) { log->add("dispatch"); }
	void barrier(int, int, int, int) { log->add("barrier"); }
};
struct Device { bool consumes_debug_markers() const { return false; } };
enum { VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT };
namespace Vulkan { typedef RefClutBatch::Cmd CommandBuffer; }
struct GSRenderer
{
	Log log;
	Cmd cmd_storage;
	Cmd *direct_cmd = &cmd_storage;
	Device dev;
	Device *device = &dev;
	uint32_t vram_size = 4u << 20;
	int clut_write_program = 0;
	struct { int gpu = 0, clut = 0; } buffers_storage;
	struct { int *gpu; int *clut; } buffers = { &buffers_storage.gpu, &buffers_storage.clut };
	uint32_t base_clut_instance = 0, next_clut_instance = 0;
	std::vector<PaletteUploadDescriptor> palette_uploads;
	static const char *psm_to_str(uint32_t) { return ""; }
	void insert_label(Cmd &, const char *fmt, ...)
	{
		char buf[256];
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(buf, sizeof(buf), fmt, ap);
		va_end(ap);
		log.events.push_back(buf);
	}
	void flush();
};

void GSRenderer::flush()
{
	if (palette_uploads.empty())
		return;

	Vulkan::CommandBuffer &cmd = *direct_cmd;
	cmd.enable_subgroup_size_control(false);
	cmd.set_program(clut_write_program);
	cmd.set_specialization_constant_mask(1);
	cmd.set_specialization_constant(0, vram_size - 1);

	cmd.set_storage_buffer(0, 0, *buffers.gpu);
	cmd.set_storage_buffer(0, BINDING_CLUT, *buffers.clut);
	CLUTDescriptor *desc = cmd.allocate_typed_constant_data<CLUTDescriptor>(0, 1, palette_uploads.size());

	CLUTDescriptor clut_desc = {};

	uint32_t instance = (base_clut_instance + 1) % CLUTInstances;

	for (PaletteUploadDescriptor &upload : palette_uploads)
	{
		clut_desc.tex_format = uint32_t(upload.tex0.desc.PSM);
		clut_desc.format = uint32_t(upload.tex0.desc.CPSM);
		clut_desc.base_pointer = uint32_t(upload.tex0.desc.CBP);
		clut_desc.instance = instance;
		clut_desc.co_uv = uint32_t(upload.texclut.desc.COU) | (uint32_t(upload.texclut.desc.COV) << 16);
		clut_desc.cbw = uint32_t(upload.texclut.desc.CBW);
		clut_desc.csa = uint32_t(upload.tex0.desc.CSA);
		clut_desc.csm = uint32_t(upload.tex0.desc.CSM);
		clut_desc.csm2_x_bias = upload.csm2_x_bias;
		clut_desc.csm2_x_offsets.x = upload.csm2_x_offsets[0];
		clut_desc.csm2_x_offsets.y = upload.csm2_x_offsets[1];
		clut_desc.csm2_x_offsets.z = upload.csm2_x_offsets[2];
		clut_desc.csm2_x_offsets.w = upload.csm2_x_offsets[3];
		clut_desc.csm1_reference_base = upload.csm1_reference_base;
		clut_desc.csm1_mask = upload.csm1_mask;

		if (!clut_desc.csm)
		{
			// CSM1
			clut_desc.co_uv = 0;
			clut_desc.cbw = 0;
		}

		instance = (instance + 1) % CLUTInstances;
		*desc++ = clut_desc;
	}

	struct Push
	{
		uint32_t count;
		uint32_t read_index;
		uint32_t wg_offset;
	};

	cmd.begin_region("flush-palette-upload");

	if (device->consumes_debug_markers())
	{
		for (size_t i = 0, n = palette_uploads.size(); i < n; i++)
		{
			PaletteUploadDescriptor &upload = palette_uploads[i];
			insert_label(cmd, "Bank %u - 0x%x - %s - %u colors - CSA %u - CSM %u - COU/V %u, %u - bias %u, incoming %u",
			             uint32_t(base_clut_instance + 1 + i) % CLUTInstances,
			             uint32_t(upload.tex0.desc.CBP) * PGS_BLOCK_ALIGNMENT_BYTES,
			             psm_to_str(uint32_t(upload.tex0.desc.CPSM)),
			             ((uint32_t(upload.tex0.desc.PSM) == PSMT8 ||
			               uint32_t(upload.tex0.desc.PSM) == PSMT8H) ? 256 : 16),
			             uint32_t(upload.tex0.desc.CSA),
			             uint32_t(upload.tex0.desc.CSM),
			             upload.texclut.desc.COU * 16,
			             upload.texclut.desc.COV,
			             upload.csm2_x_bias, upload.incoming_clut_instance);
		}
	}

	Push push = {};
	push.read_index = palette_uploads[0].incoming_clut_instance;

	size_t next_begin_index = 0;

	for (size_t i = 0, n = palette_uploads.size(); i < n; i++)
	{
		TEX0Bits &clut = palette_uploads[i].tex0.desc;

		uint32_t write_clut_index = (base_clut_instance + 1 + i) % CLUTInstances;
		bool full_replacement = clut.CSA == 0 && clut.CPSM == PSMCT32 && get_bits_per_pixel(clut.PSM) == 8;
		bool out_of_order_read = (palette_uploads[i].incoming_clut_instance + 1) % CLUTInstances != write_clut_index;

		assert(write_clut_index != palette_uploads[i].incoming_clut_instance);

		if (full_replacement || out_of_order_read)
		{
			if (i != next_begin_index)
			{
				// Flush all pending work.
				push.count = uint32_t(i - next_begin_index);
				push.wg_offset = next_begin_index;
				cmd.push_constants(&push, 0, sizeof(push));
				if (device->consumes_debug_markers())
					insert_label(cmd, "Split [%u, %u)", push.wg_offset, push.wg_offset + push.count);

				cmd.dispatch(1, 1, 1);

				if (out_of_order_read)
				{
					cmd.barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
					            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
				}
			}

			next_begin_index = i;
		}

		if (full_replacement)
		{
			// This will overwrite the full CLUT, so can split dispatch.
			// The next batch will start with a full CLUT clear, so no need to read from CLUT.
			push.read_index = UINT32_MAX;
		}
		else if (out_of_order_read)
		{
			push.read_index = palette_uploads[i].incoming_clut_instance;
			insert_label(cmd, "Hazard - incoming %u", push.read_index);
		}
	}

	push.count = uint32_t(palette_uploads.size() - next_begin_index);
	push.wg_offset = next_begin_index;
	cmd.push_constants(&push, 0, sizeof(push));
	if (device->consumes_debug_markers())
		insert_label(cmd, "Split [%u, %u)", push.wg_offset, push.wg_offset + push.count);
	cmd.dispatch(1, 1, 1);

	cmd.barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
	            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
	cmd.end_region();
	cmd.set_specialization_constant_mask(0);

	base_clut_instance = next_clut_instance;
	palette_uploads.clear();
}
}
