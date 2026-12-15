/* SPDX-License-Identifier: LGPL-3.0+ */
/* The CLUT side of a TEX0 write as it was before pgs_clut.c
 * (gs/gs_interface.cpp, cut from git): the front of handle_clut_upload --
 * whether it loads, and the load's shape and descriptor -- and
 * rewrite_forwarded_clut_upload, around stand-ins for the members they
 * read. tests/pgs/pgs_clut_equiv holds the C to them. */
#pragma once
#include <stdint.h>
#include <string.h>
#include <vector>
#include "common.h"
#include "gs_registers.hpp"
#include "pgs_util.h"
#include "shaders/swizzle_utils.h"

namespace RefClut
{
using namespace ParallelGS;
template <typename T>
static inline uint64_t pgs_reg_bits(const T &r) { uint64_t b; memcpy(&b, &r, 8); return b; }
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
struct PageRectCLUT { uint32_t csa_mask; };
struct ContextState { Reg64<TEX0Bits> tex0; Reg64<TEX1Bits> tex1; };
struct TextureSource { TEX0Bits tex0; CLAMPBits clamp; };

struct Interface
{
	uint32_t vram_size = 4 * 1024 * 1024;
	struct
	{
		ContextState ctx[2];
		Reg64<PRIMBits> prim;
		Reg64<TEXCLUTBits> texclut;
		uint32_t cached_cbp[2] = {};
	} registers;
	struct RenderPassState
	{
		struct Instance { Reg64<FRAMEBits> frame; uint32_t color_write_mask = 0; };
		Instance instances[4];
		uint32_t current_instance = 0;
		uint32_t primitive_count = 0;
		PrimitiveAttribute *prim = nullptr;
		std::vector<StateVector> state_vectors;
		std::vector<TextureSource> tex_sources;
		VertexPosition *positions = nullptr;
		VertexAttribute *attributes = nullptr;
		ivec2 scissor_lo, scissor_hi;
		uint32_t forwarded_palette_lines = UINT32_MAX;
	} render_pass;

	/* the front of handle_clut_upload: false where it returned early */
	bool clut_front(uint32_t ctx_index, PaletteUploadDescriptor &desc_out, PageRectCLUT &page_out,
	                uint32_t &w_out, uint32_t &h_out)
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
			return false;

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
			return false;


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


		desc_out = palette_desc;
		page_out = page;
		w_out = palette_width;
		h_out = palette_height;
		return true;
	}

	void rewrite_forwarded_clut_upload(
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

		uint32_t tex_index = prim_a.tex & ((1u << TEX_TEXTURE_INDEX_BITS) - 1u);
		if (tex_index >= render_pass.tex_sources.size())
			return;
		const TextureSource *source = &render_pass.tex_sources[tex_index];
		pgs_forwarded_palette lines;
		if (!pgs_forwarded_palette_lines(render_pass.positions + 3 * a_index, render_pass.attributes + 3 * a_index,
		                                 pgs_reg_bits(source->tex0), pgs_reg_bits(source->clamp),
		                                 &render_pass.scissor_lo.x, &render_pass.scissor_hi.x, &lines))
			return;

		upload.tex0.desc.CSM = TEX0Bits::CSM_LAYOUT_LINE;
		upload.tex0.desc.CBP = source->tex0.TBP0;
		upload.texclut.desc.CBW = source->tex0.TBW;
		upload.texclut.desc.COU = 0;
		upload.texclut.desc.COV = lines.row;
		upload.csm2_x_bias = lines.bias;
		uint32_t i;
		for (i = 0; i < 4; i++)
			upload.csm2_x_offsets[i] = lines.x_offsets[i];
		// Alpha is masked, so it stays the page's own.
		upload.csm1_reference_base = fb_instance.frame.desc.page(vram_size) * PGS_BLOCKS_PER_PAGE;
		upload.csm1_mask = 0xff000000u;

		palette_width = lines.width;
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

};
}
