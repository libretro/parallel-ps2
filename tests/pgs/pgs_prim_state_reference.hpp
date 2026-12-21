/* SPDX-License-Identifier: LGPL-3.0+ */
/* GSInterface::drawing_kick_update_state and
 * drawing_kick_update_state_vector as they were before pgs_prim_state.c
 * (gs/gs_interface.cpp, cut from git), around stand-ins for the members
 * they read: the texture's index is the test's (test_tex_index), the state
 * vector's index too (state_index), and the vector built is kept
 * (last_state). tests/pgs/pgs_prim_state_equiv holds the C to them. */
#pragma once
#include <stdint.h>
#include <string.h>
#include "common.h"
#include "../ref_pgs_cxx/gs_registers.hpp"

namespace RefPrimState
{
using namespace ParallelGS;
enum { MaxTextures = 64 };
enum class FBFeedbackMode { None, Sliced, Pixel, BypassHazards };
struct ContextState
{
	Reg64<TEX0Bits> tex0;
	Reg64<TEX1Bits> tex1;
	Reg64<CLAMPBits> clamp;
	Reg64<ALPHABits> alpha;
	Reg64<TESTBits> test;
	Reg64<FBABits> fba;
	Reg64<FRAMEBits> frame;
	Reg64<ZBUFBits> zbuf;
};
struct Interface
{
	struct
	{
		Reg64<PRIMBits> prim;
		ContextState ctx[2];
		Reg64<TEXABits> texa;
		Reg64<FOGCOLBits> fogcol;
		Reg64<DIMXBits> dimx;
		Reg64<DTHEBits> dthe;
		Reg64<COLCLAMPBits> colclamp;
		Reg64<PABEBits> pabe;
		Reg64<SCANMSKBits> scanmsk;
	} registers;
	struct { bool disable_mipmaps = false; } hacks;
	struct PrimitiveTemplate { uint32_t state, tex, tex2; };
	struct
	{
		PrimitiveTemplate prim_template = {};
		PrimitiveAttribute prim_attr_base = {};
		uint32_t has_complex_scanmsk_timeout = 0;
	} state_tracker;
	struct TexInfoHolder { TexInfo info; };
	struct
	{
		TexInfoHolder tex_infos[MaxTextures];
		bool is_color_feedback = false, is_depth_feedback = false;
		bool has_aa1 = false, has_scanmsk = false;
	} render_pass;
	uint32_t test_tex_index = 0, state_index = 0;
	StateVector last_state = {};

	ContextState &rendering_context(uint32_t ctxt) { return registers.ctx[ctxt]; }

	uint32_t drawing_kick_update_state_vector()
	{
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
		last_state = state;
		return state_index;
	}

	void drawing_kick_update_state(FBFeedbackMode feedback_mode, const ivec4 &uv_bb, const ivec4 &bb)
	{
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
			uint32_t tex_index = test_tex_index;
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

};
}
