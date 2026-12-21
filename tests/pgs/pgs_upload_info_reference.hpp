/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSRenderer::upload_texture's registers as they were before
 * pgs_upload_info_init, pgs_upload_level_source and
 * pgs_upload_info_next_level (gs/gs_renderer.cpp, cut from git), each
 * level's push recorded. tests/pgs/pgs_upload_info_equiv holds the C to
 * it. */
#pragma once
#include <stdint.h>
#include <vector>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"

namespace RefUploadInfo
{
using namespace ParallelGS;
struct TextureDescriptor
{
	Reg64<TEX0Bits> tex0;
	Reg64<TEXABits> texa;
	Reg64<CLAMPBits> clamp;
	Reg64<MIPTBPBits> miptbp1_3, miptbp4_6;
	struct { uint32_t x, y; } rect;
	uint32_t palette_bank;
};
struct Image
{
	uint32_t w, h;
	uint32_t get_width(uint32_t level) const { uint32_t v = w >> level; return v ? v : 1; }
	uint32_t get_height(uint32_t level) const { uint32_t v = h >> level; return v ? v : 1; }
};
/* (the field-display base: TBP0 here) */
static uint32_t rr5_render_texture_base(uint64_t tex0, uint32_t) { return (uint32_t)tex0 & 0x3fffu; }

static std::vector<std::vector<uint32_t>> run(const TextureDescriptor &desc, const Image &img, uint32_t levels)
{
	const uint32_t field_display_width = 0;
	std::vector<std::vector<uint32_t>> pushes;
	struct UploadInfo
	{
		uint32_t off_x, off_y;
		uint32_t width, height;
		uint32_t addr_block;
		uint32_t stride_block;
		uint32_t clut_offset;
		uint32_t aem;
		uint32_t ta0;
		uint32_t ta1;
		uint32_t instance;
		uint32_t umsk, ufix, vmsk, vfix;
	};

	UploadInfo info = {};

	info.off_x = desc.rect.x;
	info.off_y = desc.rect.y;
	info.clut_offset = uint32_t(desc.tex0.desc.CSA);
	info.aem = uint32_t(desc.texa.desc.AEM);
	info.ta0 = uint32_t(desc.texa.desc.TA0);
	info.ta1 = uint32_t(desc.texa.desc.TA1);
	info.instance = desc.palette_bank;
	info.umsk = UINT32_MAX;
	info.vmsk = UINT32_MAX;

	bool s_region_repeat = uint32_t(desc.clamp.desc.WMS) == CLAMPBits::REGION_REPEAT;
	bool t_region_repeat = uint32_t(desc.clamp.desc.WMT) == CLAMPBits::REGION_REPEAT;

	if (s_region_repeat)
	{
		info.umsk = uint32_t(desc.clamp.desc.MINU);
		info.ufix = uint32_t(desc.clamp.desc.MAXU);
	}

	if (t_region_repeat)
	{
		info.vmsk = uint32_t(desc.clamp.desc.MINV);
		info.vfix = uint32_t(desc.clamp.desc.MAXV);
	}

	const struct
	{
		uint32_t addr, stride;
	} table[] = {
		{ uint32_t(rr5_render_texture_base(desc.tex0.bits, field_display_width)), uint32_t(desc.tex0.desc.TBW) },
		{ uint32_t(desc.miptbp1_3.desc.TBP1), uint32_t(desc.miptbp1_3.desc.TBW1) },
		{ uint32_t(desc.miptbp1_3.desc.TBP2), uint32_t(desc.miptbp1_3.desc.TBW2) },
		{ uint32_t(desc.miptbp1_3.desc.TBP3), uint32_t(desc.miptbp1_3.desc.TBW3) },
		{ uint32_t(desc.miptbp4_6.desc.TBP1), uint32_t(desc.miptbp4_6.desc.TBW1) },
		{ uint32_t(desc.miptbp4_6.desc.TBP2), uint32_t(desc.miptbp4_6.desc.TBW2) },
		{ uint32_t(desc.miptbp4_6.desc.TBP3), uint32_t(desc.miptbp4_6.desc.TBW3) },
	};

	for (uint32_t level = 0; level < levels; level++)
	{
		info.addr_block = table[level].addr;
		info.stride_block = table[level].stride;
		info.width = img.get_width(level);
		info.height = img.get_height(level);

		pushes.push_back(std::vector<uint32_t>((const uint32_t *)&info, (const uint32_t *)&info + 15));


		if (levels > 1)
		{
			if (s_region_repeat)
			{
				info.ufix >>= 1;
				info.umsk >>= 1;
			}

			if (t_region_repeat)
			{
				info.vfix >>= 1;
				info.vmsk >>= 1;
			}

			info.off_x >>= 1;
			info.off_y >>= 1;
		}
	}

	return pushes;
}
}
