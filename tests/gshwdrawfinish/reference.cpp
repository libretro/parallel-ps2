/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWDrawFinish.c replaces (the last part of
 * GSRendererHW::Draw: the draw finished), cut as it was at 8fd30f646 and
 * kept as it was: made a free function of the C state that takes the
 * earlier parts' locals, the state's own reached through GSState, the
 * renderer's through the C view, its wrappers over the C functions
 * (driver.c's stand-ins), as GSRendererHW.h and GSTextureCache.h had
 * them. Generated; not edited. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "common/Pcsx2Defs.h"
#include "common/MathUtils.h"
#include "GS/GSVector.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSState.h"
#include "GS/GSUtil.h"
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
	bool OI_BlitFMV(GSTextureCache::Target* _rt, GSTextureCache::Source* t, const GSVector4i& r_draw)
	{
		return gs_hw_oi_blit_fmv(AsC(), _rt, t, r_draw.v);
	}
	bool TryTargetClear(GSTextureCache::Target* rt, GSTextureCache::Target* ds, bool preserve_rt_color, bool preserve_depth)
	{
		return gs_hw_try_target_clear(AsC(), rt, ds, preserve_rt_color, preserve_depth);
	}
	void DrawPrims(GSTextureCache::Target* rt, GSTextureCache::Target* ds, GSTextureCache::Source* tex, const TextureMinMaxResult& tmm)
	{
		gs_tex_minmax m;
		m.coverage.x = tmm.coverage.x;
		m.coverage.y = tmm.coverage.y;
		m.coverage.z = tmm.coverage.z;
		m.coverage.w = tmm.coverage.w;
		m.uses_boundary = tmm.uses_boundary;
		gs_hw_draw_prims(AsC(), rt, ds, tex, &m);
	}
	u32 GetEffectiveTextureShuffleFbmsk() const { return gs_hw_texture_shuffle_fbmsk(AsC()); }
	bool CanUpscale() { return gs_hw_can_upscale(); }
	bool IsSampleMapDraw(const GSTextureCache::Source* tex) { return gs_hw_is_sample_map_draw(AsC(), tex); }
	void CleanupDraw(bool invalidate_temp_src) { gs_hw_cleanup_draw(AsC(), invalidate_temp_src); }
};

/* the renderer's own, through the C view; the state's through GSState */
#define REF_SELF GSState& S = *static_cast<GSState*>(&r_->gs); RefHW H = {r_}; (void)S; (void)H;
#define m_vt S.m_vt
#define m_context S.m_context
#define m_mem S.m_mem
#define m_r S.m_r
#define m_vertex S.m_vertex
#define m_channel_shuffle S.m_channel_shuffle
#define s_n gs_state_n
#define OI_BlitFMV H.OI_BlitFMV
#define TryTargetClear H.TryTargetClear
#define DrawPrims H.DrawPrims
#define IsSampleMapDraw H.IsSampleMapDraw
#define GetEffectiveTextureShuffleFbmsk() H.GetEffectiveTextureShuffleFbmsk()
#define CleanupDraw H.CleanupDraw
#define AsC() H.AsC()
#define m_oi (r_->hw.m_oi)
#define m_cached_ctx (*static_cast<GSHWCachedCtx*>(&r_->hw.m_cached_ctx))
#define m_texture_shuffle_info (r_->hw.m_texture_shuffle_info)
#define g_texture_cache (static_cast<GSTextureCache*>(g_tc))

static void ref_DrawFinish(gs_renderer_hw* r_, gs_hw_draw_start* d)
{
	REF_SELF
	const GSDrawingContext* context = m_context;
	GSTextureCache::Source* src = static_cast<GSTextureCache::Source*>(d->draw_src);
	GSTextureCache::Target* rt = static_cast<GSTextureCache::Target*>(d->draw_rt);
	GSTextureCache::Target* ds = static_cast<GSTextureCache::Target*>(d->draw_ds);
	GSTextureCache::Target* old_rt = static_cast<GSTextureCache::Target*>(d->draw_old_rt);
	GSTextureCache::Target* old_ds = static_cast<GSTextureCache::Target*>(d->draw_old_ds);
	const int is_possible_mem_clear = d->draw_mem_clear;
	const bool preserve_rt_color = d->draw_preserve_rt_color;
	const bool preserve_depth = d->draw_preserve_depth;
	const bool can_update_size = d->draw_can_update_size;
	const bool draw_sprite_tex = d->draw_sprite_tex;
	const u32 fm = d->draw_fm;
	const u32 zm = d->draw_zm;
	const u32 fm_mask = d->draw_fm_mask;
	const GSVector2i resolution(d->draw_resolution.x, d->draw_resolution.y);
	TextureMinMaxResult tmm;
	tmm.coverage = GSVector4i(d->draw_tmm.coverage.x, d->draw_tmm.coverage.y, d->draw_tmm.coverage.z, d->draw_tmm.coverage.w);
	tmm.uses_boundary = d->draw_tmm.uses_boundary;

	bool skip_draw = false;
	if (!GSConfig.UserHacks_DisableSafeFeatures && is_possible_mem_clear)
		skip_draw = TryTargetClear(rt, ds, preserve_rt_color, preserve_depth);

	if (rt)
	{
		// Always update the preloaded data (marks s_n to last draw or newer)
		if (rt->m_last_draw >= s_n || m_texture_shuffle_info || m_channel_shuffle || (!rt->m_dirty.empty() && !rt->m_dirty.GetTotalRect(rt->m_TEX0, rt->m_unscaled_size).rintersect(m_r).rempty()))
		{
			const u32 alpha = m_cached_ctx.FRAME.FBMSK >> 24;
			const u32 alpha_mask = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk >> 24;
			rt->Update(m_texture_shuffle_info || (alpha != 0 && (alpha & alpha_mask) != alpha_mask) || (!alpha && S.GetAlphaMinMax().max > 128));
		}
		else
			rt->m_age = 0;
	}
	if (ds)
	{
		if (ds->m_last_draw >= s_n || m_texture_shuffle_info || m_channel_shuffle || (!ds->m_dirty.empty() && !ds->m_dirty.GetTotalRect(ds->m_TEX0, ds->m_unscaled_size).rintersect(m_r).rempty()))
			ds->Update();
		else
			ds->m_age = 0;
	}

	if (src && src->m_shared_texture && src->m_texture != src->m_from_target->m_texture)
	{
		// Target texture changed, update reference.
		src->m_texture = src->m_from_target->m_texture;
	}

	if (m_oi && !m_oi(AsC(), rt ? rt->m_texture : nullptr, ds ? ds->m_texture : nullptr, src))
	{
		CleanupDraw(true);
		return;
	}

	if (!OI_BlitFMV(rt, src, m_r))
	{
		CleanupDraw(true);
		return;
	}

	// A couple of hack to avoid upscaling issue. So far it seems to impacts mostly sprite
	// Note: first hack corrects both position and texture coordinate
	// Note: second hack corrects only the texture coordinate
	// Be careful to not correct downscaled targets, this can get messy and break post processing
	// but it still needs to adjust native stuff from memory as it's not been compensated for upscaling (Dragon Quest 8 font for example).
	if (H.CanUpscale() && (m_vt.m_primclass == GS_SPRITE_CLASS) && rt && rt->GetScale() > 1.0f)
	{
		const u32 count = m_vertex.next;
		GSVertex* v = &m_vertex.buff[0];

		// Hack to avoid vertical black line in various games (ace combat/tekken)
		if (GSConfig.UserHacks_AlignSpriteX)
		{
			// Note for performance reason I do the check only once on the first
			// primitive
			const int win_position = v[1].XYZ.X - context->XYOFFSET.OFX;
			const bool unaligned_position = ((win_position & 0xF) == 8);
			const bool unaligned_texture = ((v[1].U & 0xF) == 0) && S.PRIM->FST; // I'm not sure this check is useful
			const bool hole_in_vertex = (count < 4) || (v[1].XYZ.X != v[2].XYZ.X);
			if (hole_in_vertex && unaligned_position && (unaligned_texture || !S.PRIM->FST))
			{
				// Normaly vertex are aligned on full pixels and texture in half
				// pixels. Let's extend the coverage of an half-pixel to avoid
				// hole after upscaling
				for (u32 i = 0; i < count; i += 2)
				{
					v[i + 1].XYZ.X += 8;
					// I really don't know if it is a good idea. Neither what to do for !S.PRIM->FST
					if (unaligned_texture)
						v[i + 1].U += 8;
				}
			}
		}

		// Noting to do if no texture is sampled. A source the sample map
		// reads picks its texels from the coordinates as the game gave them,
		// so it is left alone.
		if (S.PRIM->FST && draw_sprite_tex && !(src && src->m_scaled_indexed) && !IsSampleMapDraw(src))
		{
			if ((GSConfig.UserHacks_RoundSprite > 1) || (GSConfig.UserHacks_RoundSprite == 1 && !m_vt.IsLinear()))
			{
				if (m_vt.IsLinear())
					gs_hw_round_sprite_offset_linear(AsC());
				else
					gs_hw_round_sprite_offset_nearest(AsC());
			}
		}
		else
		{
			; // vertical line in Yakuza (note check m_userhacks_align_sprite_X behavior)
		}
	}

	//
	const GSVector4i real_rect = m_r;

	if (!skip_draw)
		DrawPrims(rt, ds, src, tmm);

	//

	// Temporary source *must* be invalidated before normal, because otherwise it'll be double freed.
	g_texture_cache->InvalidateTemporarySource();

	// Invalidation of old targets when changing to double-buffering.
	if (old_rt)
		g_texture_cache->InvalidateVideoMemType(GSTextureCache::RenderTarget, old_rt->m_base_block);
	if (old_ds)
		g_texture_cache->InvalidateVideoMemType(GSTextureCache::DepthStencil, old_ds->m_base_block);

	if ((fm & fm_mask) != fm_mask && rt)
	{
		//rt->m_valid = rt->m_valid.runion(r);
		// Limit to 2x the vertical height of the resolution (for double buffering)
		rt->UpdateValidity(real_rect, can_update_size || (real_rect.w <= (resolution.y * 2) && !m_texture_shuffle_info));

		g_texture_cache->InvalidateVideoMem(context->offset.fb, real_rect, false, nullptr,
			m_texture_shuffle_info ? GetEffectiveTextureShuffleFbmsk() : fm);

		// Remove overwritten Zs at the FBP.
		g_texture_cache->InvalidateVideoMemType(GSTextureCache::DepthStencil, gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes),
			m_cached_ctx.FRAME.PSM, m_texture_shuffle_info ? GetEffectiveTextureShuffleFbmsk() : fm, false, ds);
	}

	if (zm != 0xffffffff && ds)
	{
		//ds->m_valid = ds->m_valid.runion(r);
		// Limit to 2x the vertical height of the resolution (for double buffering)
		ds->UpdateValidity(real_rect, can_update_size || (real_rect.w <= (resolution.y * 2) && !m_texture_shuffle_info));

		g_texture_cache->InvalidateVideoMem(context->offset.zb, real_rect, false);

		// Remove overwritten RTs at the ZBP.
		g_texture_cache->InvalidateVideoMemType(
			GSTextureCache::RenderTarget, gs_zbuf_block_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes), m_cached_ctx.ZBUF.PSM, zm, false, rt);
	}

	if (rt)
	{
		rt->m_last_draw = s_n;
		rt->m_drawn_at_width = m_cached_ctx.FRAME.FBW == rt->m_TEX0.TBW && !m_texture_shuffle_info && !m_channel_shuffle;
	}

	if (ds)
		ds->m_last_draw = s_n;
#ifdef DISABLE_HW_TEXTURE_CACHE
	if (rt)
		g_texture_cache->Read(rt, real_rect);
#endif

	CleanupDraw(false);
}

extern "C" void ref_draw_finish(gs_renderer_hw* r, gs_hw_draw_start* d) { ref_DrawFinish(r, d); }
