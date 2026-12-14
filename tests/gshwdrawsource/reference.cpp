/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWDrawSource.c replaces (the fifth part of
 * GSRendererHW::Draw: the source fitted to the targets), cut as it was at
 * f3ff305d4 and kept as it was: made a free function of the C state that
 * takes the earlier parts' locals and hands the texels read on, the
 * state's own reached through GSState, the renderer's through the C view,
 * its wrappers over the C functions (driver.c's stand-ins), as
 * GSRendererHW.h and GSTextureCache.h had them. Generated; not edited. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "common/Pcsx2Defs.h"
#include "common/MathUtils.h"
#include "GS/GSVector.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSState.h"
#include "GS/GSUtil.h"
#include "GS/GSDepthAddress.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSHWShuffle.h"
#include "GS/Renderers/HW/GSTextureCache.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/Common/GSTexture.h"

typedef GSState::TextureMinMaxResult TextureMinMaxResult;

/* the renderer's wrappers, as GSRendererHW.h had them, of the C view */
struct RefHW
{
	gs_renderer_hw* r;
	gs_renderer_hw* AsC() const { return r; }
	void DetectTextureShuffle() { gs_hw_detect_texture_shuffle(AsC()); }
	void DetectTextureShuffleSecondPass(GSTextureCache::Target* rt, GSTextureCache::Source* tex)
	{
		gs_hw_detect_texture_shuffle_second_pass(AsC(), rt, tex);
	}
	bool IsSplitTextureShuffle(GSTextureCache::Target* rt) { return gs_hw_is_split_texture_shuffle(AsC(), rt); }
	bool IsPossibleChannelShuffle() const { return gs_hw_is_possible_channel_shuffle(AsC()); }
	bool IsChannelShuffleIdentity(bool position) const { return gs_hw_is_channel_shuffle_identity(AsC(), position); }
	bool IsPageCopy() const { return gs_hw_is_page_copy(AsC()); }
	void CleanupDraw(bool invalidate_temp_src) { gs_hw_cleanup_draw(AsC(), invalidate_temp_src); }
};

/* the renderer's own, through the C view; the state's through GSState */
#define REF_SELF GSState& S = *static_cast<GSState*>(&r_->gs); RefHW H = {r_}; (void)S; (void)H;
#define m_vt S.m_vt
#define m_context S.m_context
#define m_mem S.m_mem
#define m_r S.m_r
#define m_channel_shuffle S.m_channel_shuffle
#define m_process_texture S.m_process_texture
#define GetTex0Layer S.GetTex0Layer
#define GetTextureMinMax S.GetTextureMinMax
#define DetectTextureShuffle() H.DetectTextureShuffle()
#define DetectTextureShuffleSecondPass H.DetectTextureShuffleSecondPass
#define IsSplitTextureShuffle H.IsSplitTextureShuffle
#define IsPossibleChannelShuffle() H.IsPossibleChannelShuffle()
#define IsChannelShuffleIdentity H.IsChannelShuffleIdentity
#define IsPageCopy() H.IsPageCopy()
#define CleanupDraw H.CleanupDraw
#define m_cached_ctx (*static_cast<GSHWCachedCtx*>(&r_->hw.m_cached_ctx))
#define m_texture_shuffle_info (r_->hw.m_texture_shuffle_info)
#define m_channel_shuffle_partial (r_->hw.m_channel_shuffle_partial)
#define m_channel_shuffle_page_copy (r_->hw.m_channel_shuffle_page_copy)
#define m_last_channel_shuffle_fbmsk (r_->hw.m_last_channel_shuffle_fbmsk)
#define m_last_channel_shuffle_fbp (r_->hw.m_last_channel_shuffle_fbp)
#define m_last_channel_shuffle_tbw (r_->hw.m_last_channel_shuffle_tbw)
#define m_last_channel_shuffle_pgs (r_->hw.m_last_channel_shuffle_pgs)
#define m_last_channel_shuffle_end_block (r_->hw.m_last_channel_shuffle_end_block)
#define g_texture_cache (static_cast<GSTextureCache*>(g_tc))

static bool ref_DrawSource(gs_renderer_hw* r_, gs_hw_draw_start* d)
{
	REF_SELF
	const GSDrawingContext* context = m_context;
	const GSLocalMemory::psm_t& tex_psm = GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM];
	GSTextureCache::Source* src = static_cast<GSTextureCache::Source*>(d->draw_src);
	GSTextureCache::Target* rt = static_cast<GSTextureCache::Target*>(d->draw_rt);
	GSTextureCache::Target* ds = static_cast<GSTextureCache::Target*>(d->draw_ds);
	const GIFRegTEX0 TEX0 = d->draw_TEX0;
	const bool mipmap_active = d->draw_mipmap_active;
	TextureMinMaxResult tmm;
	tmm.coverage = GSVector4i(d->draw_tmm.coverage.x, d->draw_tmm.coverage.y, d->draw_tmm.coverage.z, d->draw_tmm.coverage.w);
	tmm.uses_boundary = d->draw_tmm.uses_boundary;

	if (m_process_texture)
	{
		GIFRegCLAMP MIP_CLAMP = m_cached_ctx.CLAMP;

		if (rt)
		{
			// Texture-shuffle detection: classify the draw and store the
			// result in m_texture_shuffle_info, consumed directly below.
			DetectTextureShuffle();
			DetectTextureShuffleSecondPass(rt, src);
		};

		if (m_texture_shuffle_info && IsSplitTextureShuffle(rt))
		{
			// If TEX0 == FBP, we're going to have a source left in the TC.
			// That source will get used in the actual draw unsafely, so kick it out.
			if (gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) == m_cached_ctx.TEX0.TBP0)
				g_texture_cache->InvalidateVideoMem(context->offset.fb, m_r, false);

			CleanupDraw(true);
			return false;
		}

		if ((src->m_target || (gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) == m_cached_ctx.TEX0.TBP0)) && IsPossibleChannelShuffle() &&
			IsChannelShuffleIdentity(!IsPageCopy()))
		{
			if (!src->m_target)
			{
				g_texture_cache->ReplaceSourceTexture(src, rt->GetTexture(), rt->GetScale(), rt->GetUnscaledSize(), nullptr, true);
				src->m_from_target = rt;
				src->m_from_target_TEX0 = rt->m_TEX0;
				src->m_from_target_base_block = rt->m_base_block;
				src->m_target = true;
				src->m_target_direct = true;
				src->m_valid_rect = rt->m_valid;
				src->m_alpha_minmax.min = rt->m_alpha_min;
				src->m_alpha_minmax.max = rt->m_alpha_max;
			}

			m_channel_shuffle = true;
			m_channel_shuffle_partial = false;
			m_channel_shuffle_page_copy = false;
			m_last_channel_shuffle_fbmsk = m_context->FRAME.FBMSK;
			if (rt)
			{
				m_last_channel_shuffle_fbp = rt->m_base_block;
				m_last_channel_shuffle_tbw = rt->m_TEX0.TBW;
				m_last_channel_shuffle_pgs = GSLocalMemory::m_psm[rt->m_TEX0.PSM].pgs;
				// Urban Chaos goes from Z16 to C32, so let's just use the rt's original end block.
				if (!src->m_from_target || GSLocalMemory::m_psm[src->m_from_target_TEX0.PSM].bpp != GSLocalMemory::m_psm[rt->m_TEX0.PSM].bpp)
					m_last_channel_shuffle_end_block = rt->m_end_block;
				else
					m_last_channel_shuffle_end_block = (rt->m_base_block + (src->m_from_target->m_end_block - src->m_from_target_TEX0.TBP0));

				if (m_last_channel_shuffle_end_block < rt->m_base_block)
					m_last_channel_shuffle_end_block += gs_depth_block_mask(m_mem.m_vm_bytes) + 1u;

				// if the RT is bigger, then use that instead.
				if (m_last_channel_shuffle_end_block < rt->m_end_block)
					m_last_channel_shuffle_end_block = rt->m_end_block;
			}
		}
		else
		{
			m_channel_shuffle = false;
		}
		const int tw = 1 << TEX0.TW;
		const int th = 1 << TEX0.TH;
		const bool is_shuffle = m_channel_shuffle || m_texture_shuffle_info;

		// If m_src is from a target that isn't the same size as the texture, texture sample edge modes won't work quite the same way
		// If the game actually tries to access stuff outside of the rendered target, it was going to get garbage anyways so whatever
		// But the game could issue reads that wrap to valid areas, so move wrapping to the shader if wrapping is used
		const GSVector2i unscaled_size = src->m_target ? src->GetRegionSize() : src->GetUnscaledSize();

		if (!is_shuffle && m_cached_ctx.CLAMP.WMS == CLAMP_REPEAT && (tmm.uses_boundary & TextureMinMaxResult::USES_BOUNDARY_U) && unscaled_size.x != tw)
		{
			// Our shader-emulated region repeat doesn't upscale :(
			// Try to avoid it if possible
			// TODO: Upscale-supporting shader-emulated region repeat
			if (unscaled_size.x < tw && m_vt.m_min.t.x > -(tw - unscaled_size.x) && m_vt.m_max.t.x < tw)
			{
				// Game only extends into data we don't have (but doesn't wrap around back onto good data), clamp seems like the most reasonable solution
				m_cached_ctx.CLAMP.WMS = CLAMP_CLAMP;
			}
			else
			{
				m_cached_ctx.CLAMP.WMS = CLAMP_REGION_REPEAT;
				m_cached_ctx.CLAMP.MINU = (1 << m_cached_ctx.TEX0.TW) - 1;
				m_cached_ctx.CLAMP.MAXU = 0;
			}
		}
		if (!is_shuffle && m_cached_ctx.CLAMP.WMT == CLAMP_REPEAT && (tmm.uses_boundary & TextureMinMaxResult::USES_BOUNDARY_V) && unscaled_size.y != th)
		{
			if (unscaled_size.y < th && m_vt.m_min.t.y > -(th - unscaled_size.y) && m_vt.m_max.t.y < th)
			{
				m_cached_ctx.CLAMP.WMT = CLAMP_CLAMP;
			}
			else
			{
				m_cached_ctx.CLAMP.WMT = CLAMP_REGION_REPEAT;
				m_cached_ctx.CLAMP.MINV = (1 << m_cached_ctx.TEX0.TH) - 1;
				m_cached_ctx.CLAMP.MAXV = 0;
			}
		}

		// Round 2
		if (mipmap_active && !tex_psm.depth && !src->m_from_hash_cache)
		{
			// Upload remaining texture layers
			const GSVector4 tmin = m_vt.m_min.t;
			const GSVector4 tmax = m_vt.m_max.t;

			// Backup original coverage.
			const GSVector4i coverage = tmm.coverage;

			for (int layer = r_->hw.m_lod.x + 1; layer <= r_->hw.m_lod.y; layer++)
			{
				const GIFRegTEX0 MIP_TEX0(GetTex0Layer(layer));

				MIP_CLAMP.MINU >>= 1;
				MIP_CLAMP.MINV >>= 1;
				MIP_CLAMP.MAXU >>= 1;
				MIP_CLAMP.MAXV >>= 1;

				m_vt.m_min.t *= 0.5f;
				m_vt.m_max.t *= 0.5f;

				tmm = GetTextureMinMax(MIP_TEX0, MIP_CLAMP, m_vt.IsLinear(), false);

				src->UpdateLayer(MIP_TEX0, tmm.coverage, layer - r_->hw.m_lod.x);
			}

			// we don't need to generate mipmaps since they were provided
			src->m_texture->ClearMipmapGenerationFlag();
			m_vt.m_min.t = tmin;
			m_vt.m_max.t = tmax;

			// Restore original coverage.
			tmm.coverage = coverage;
		}
	}

	if (rt)
	{
		// Be sure texture shuffle detection is properly propagated
		// Otherwise set or clear the flag (Code in texture cache only set the flag)
		// Note: it is important to clear the flag when RT is used as a real 16 bits target.
		rt->m_32_bits_fmt = m_texture_shuffle_info || (GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].bpp != 16);
	}

	// Do the same for the depth target. Jackie Chan Adventures swaps from C32 to Z16 after a clear.
	if (ds)
		ds->m_32_bits_fmt = (GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].bpp != 16);

	d->draw_tmm.coverage.x = tmm.coverage.x;
	d->draw_tmm.coverage.y = tmm.coverage.y;
	d->draw_tmm.coverage.z = tmm.coverage.z;
	d->draw_tmm.coverage.w = tmm.coverage.w;
	d->draw_tmm.uses_boundary = tmm.uses_boundary;
	return true;
}

extern "C" bool ref_draw_source(gs_renderer_hw* r, gs_hw_draw_start* d) { return ref_DrawSource(r, d); }
