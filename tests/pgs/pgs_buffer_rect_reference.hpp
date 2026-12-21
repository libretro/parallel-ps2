/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSInterface::compute_fb_rect and compute_z_rect before
 * pgs_compute_buffer_page_rect (gs/gs_interface.cpp, cut from git), around
 * stand-ins for what they read. tests/pgs/pgs_buffer_rect_equiv holds the
 * C to them. */
#pragma once
#include <assert.h>
#include <stdint.h>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"
#include "pgs_util.h"

namespace RefBufferRect
{
using namespace ParallelGS;
typedef pgs_page_rect PageRect;
static inline PageRect compute_page_rect(uint32_t base_256, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                                         uint32_t row_length_64, uint32_t psm)
{
	return pgs_compute_page_rect(base_256, x, y, width, height, row_length_64, psm);
}
static inline uint32_t psm_word_write_mask(uint32_t psm) { return pgs_psm_word_write_mask(psm); }
struct RenderPassState
{
	struct Instance
	{
		ivec4 bb;
		Reg64<FRAMEBits> frame;
		Reg64<ZBUFBits> zbuf;
		uint32_t fb_page_width_log2, fb_page_height_log2, z_page_width_log2, z_page_height_log2;
	};
	Instance instances[1];
	uint32_t current_instance;
};

static PageRect compute_fb_rect(const RenderPassState &render_pass, uint32_t vram_size)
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

static PageRect compute_z_rect(const RenderPassState &render_pass, uint32_t vram_size)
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
}
