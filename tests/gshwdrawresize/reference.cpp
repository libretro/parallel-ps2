/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWDrawResize.c replaces (the sixth part of
 * GSRendererHW::Draw: the targets brought up to the draw), cut as it was
 * at fa661df08 and kept as it was: made a free function of the C state
 * that takes the earlier parts' locals and hands its own on, the state's
 * own reached through GSState, the renderer's through the C view, its
 * wrappers over the C functions (driver.c's stand-ins), as GSRendererHW.h,
 * GSTextureCache.h and GSDevice.h had them. Generated; not edited. */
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

/* the renderer's wrappers, as GSRendererHW.h had them, of the C view */
struct RefHW
{
	gs_renderer_hw* r;
	gs_renderer_hw* AsC() const { return r; }
	bool TextureCoversWithoutGapsNotEqual() { return gs_hw_texture_covers_without_gaps_not_equal(AsC()); }
	u32 GetEffectiveTextureShuffleFbmsk() const { return gs_hw_texture_shuffle_fbmsk(AsC()); }
	bool ShuffleKeepsLayout() const { return gs_hw_shuffle_keeps_layout(AsC()); }
};

/* the device's copy, as GSDevice.h had it, of the C one */
struct RefDev
{
	void CopyRect(GSTexture* sTex, GSTexture* dTex, const GSVector4i& r, u32 destX, u32 destY)
	{
		gs_recti rc;
		rc.x = r.x;
		rc.y = r.y;
		rc.z = r.z;
		rc.w = r.w;
		g_gs_device_c->m_ops->copy_rect(g_gs_device_c, sTex, dTex, &rc, destX, destY);
	}
};
static RefDev s_refdev;
#undef g_gs_device
#define g_gs_device (&s_refdev)

/* the renderer's own, through the C view; the state's through GSState */
#define REF_SELF GSState& S = *static_cast<GSState*>(&r_->gs); RefHW H = {r_}; (void)S; (void)H;
#define m_vt S.m_vt
#define m_context S.m_context
#define m_mem S.m_mem
#define m_r S.m_r
#define m_vertex S.m_vertex
#define m_index S.m_index
#define m_channel_shuffle S.m_channel_shuffle
#define m_primitive_covers_without_gaps S.m_primitive_covers_without_gaps
#define PCRTCDisplays S.PCRTCDisplays
#define TextureCoversWithoutGapsNotEqual() H.TextureCoversWithoutGapsNotEqual()
#define GetEffectiveTextureShuffleFbmsk() H.GetEffectiveTextureShuffleFbmsk()
#define ShuffleKeepsLayout() H.ShuffleKeepsLayout()
#define m_cached_ctx (*static_cast<GSHWCachedCtx*>(&r_->hw.m_cached_ctx))
#define m_texture_shuffle_info (r_->hw.m_texture_shuffle_info)
#define m_split_texture_shuffle_pages (r_->hw.m_split_texture_shuffle_pages)
#define g_texture_cache (static_cast<GSTextureCache*>(g_tc))

static void ref_DrawResize(gs_renderer_hw* r_, gs_hw_draw_start* d)
{
	REF_SELF
	GSTextureCache::Source* src = static_cast<GSTextureCache::Source*>(d->draw_src);
	GSTextureCache::Target* rt = static_cast<GSTextureCache::Target*>(d->draw_rt);
	GSTextureCache::Target* ds = static_cast<GSTextureCache::Target*>(d->draw_ds);
	const int is_possible_mem_clear = d->draw_mem_clear;
	const GSVector2i t_size(d->draw_t_size.x, d->draw_t_size.y);
	GIFRegTEX0 FRAME_TEX0 = d->draw_FRAME_TEX0;
	GIFRegTEX0 ZBUF_TEX0 = d->draw_ZBUF_TEX0;
	const u32 physical_zbuf_bp = d->draw_physical_zbuf_bp;
	const u32 fm = d->draw_fm;
	const u32 zm = d->draw_zm;
	bool preserve_rt_color = d->draw_preserve_rt_color;
	const bool preserve_rt_alpha = d->draw_preserve_rt_alpha;
	bool preserve_depth = d->draw_preserve_depth;

	// Deferred update of TEX0. We don't want to change it when we're doing a shuffle/clear, because it
	// may increase the buffer width, or change PSM, which breaks P8 conversion amongst other things.
	const bool can_update_size = !is_possible_mem_clear && !m_texture_shuffle_info && !m_channel_shuffle;
	if (!m_texture_shuffle_info && !m_channel_shuffle)
	{
		// Try to turn blits in to single sprites, saves upscaling problems when striped clears/blits.
		if (m_vt.m_primclass == GS_SPRITE_CLASS && m_primitive_covers_without_gaps == GSState::NoGapsType::FullCover && m_index.tail > 2 && (!S.PRIM->TME || TextureCoversWithoutGapsNotEqual()) && m_vt.m_eq.rgba == 0xFFFF)
		{
			// Full final framebuffer only.
			const GSVector2i fb_size = PCRTCDisplays.GetFramebufferSize(-1);
			if (abs(fb_size.x - m_r.width()) <= 1 && abs(fb_size.y - m_r.height()) <= 1)
			{
				GSVertex* v = m_vertex.buff;

				v[0].XYZ.Z = v[1].XYZ.Z;
				v[0].RGBAQ = v[1].RGBAQ;
				v[0].FOG = v[1].FOG;
				m_vt.m_eq.rgba = 0xFFFF;
				m_vt.m_eq.z = true;
				m_vt.m_eq.f = true;

				v[1].XYZ.X = v[m_index.tail - 1].XYZ.X;
				v[1].XYZ.Y = v[m_index.tail - 1].XYZ.Y;

				if (S.PRIM->FST)
				{
					v[1].U = v[m_index.tail - 1].U;
					v[1].V = v[m_index.tail - 1].V;
				}
				else
				{
					v[1].ST.S = v[m_index.tail - 1].ST.S;
					v[1].ST.T = v[m_index.tail - 1].ST.T;
					v[1].RGBAQ.Q = v[m_index.tail - 1].RGBAQ.Q;
				}

				m_vertex.head = m_vertex.tail = m_vertex.next = 2;
				m_index.tail = 2;
			}
		}
		const bool blending_cd = S.PRIM->ABE && !m_context->ALPHA.IsOpaque();
		if (rt && ((!is_possible_mem_clear || blending_cd) || rt->m_TEX0.PSM != FRAME_TEX0.PSM))
		{
			if (rt->m_TEX0.TBW != FRAME_TEX0.TBW && !m_cached_ctx.ZBUF.ZMSK && (m_cached_ctx.FRAME.FBMSK & 0xFF000000))
			{
				// Alpha could be a font, and since the width is changing it's no longer valid.
				// Be careful of downsize copies or other effects, checking Z MSK should hopefully be enough.. (Okami).
				if (m_cached_ctx.FRAME.FBMSK & 0x0F000000)
					rt->m_valid_alpha_low = false;
				if (m_cached_ctx.FRAME.FBMSK & 0xF0000000)
					rt->m_valid_alpha_high = false;
			}
			rt->m_TEX0 = FRAME_TEX0;
			rt->m_base_block = gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes);
		}

		if (ds && (!is_possible_mem_clear || ds->m_TEX0.PSM != ZBUF_TEX0.PSM || (rt && ds->m_TEX0.TBW != rt->m_TEX0.TBW)))
		{
			ds->m_TEX0 = ZBUF_TEX0;
			ds->m_base_block = physical_zbuf_bp;
		}
	}
	else if (!m_texture_shuffle_info)
	{
		// Allow FB PSM to update on channel shuffle, it should be correct, unlike texture shuffle.
		// The FBW should also be okay, since it's coming from the source.
		if (rt)
		{
			const bool update_fbw = (m_channel_shuffle && src->m_target) && (!S.PRIM->ABE || S.IsOpaque() || m_context->ALPHA.IsBlack()) && !ShuffleKeepsLayout();
			rt->m_TEX0.TBW = update_fbw ? FRAME_TEX0.TBW : pcsx2_max_i(rt->m_TEX0.TBW, FRAME_TEX0.TBW);
			rt->m_TEX0.PSM = FRAME_TEX0.PSM;
		}
		if (ds)
		{
			ds->m_TEX0.TBW = pcsx2_max_i(ds->m_TEX0.TBW, ZBUF_TEX0.TBW);
			ds->m_TEX0.PSM = ZBUF_TEX0.PSM;
		}
	}

	// Figure out which channels we're writing.
	if (rt)
		rt->UpdateValidChannels(rt->m_TEX0.PSM, m_texture_shuffle_info ? GetEffectiveTextureShuffleFbmsk() : fm);
	if (ds)
		ds->UpdateValidChannels(ZBUF_TEX0.PSM, zm);

	const GSVector2i resolution = PCRTCDisplays.GetResolution();
	GSTextureCache::Target* old_rt = nullptr;
	GSTextureCache::Target* old_ds = nullptr;

	// If the draw is dated, we're going to expand in to black, so it's just a pointless rescale which will mess up our valid rects and end blocks.
	if(!(m_cached_ctx.TEST.DATE && m_cached_ctx.TEST.DATM))
	{
		GSVector2i new_size = t_size;

		// We need to adjust the size if it's a texture shuffle as we could end up making the RT twice the size.
		if (src && m_texture_shuffle_info && m_split_texture_shuffle_pages == 0)
		{
			if ((new_size.x > src->m_valid_rect.z && m_vt.m_max.p.x == new_size.x) || (new_size.y > src->m_valid_rect.w && m_vt.m_max.p.y == new_size.y))
			{
				if (new_size.y <= src->m_valid_rect.w && (rt->m_TEX0.TBW != m_cached_ctx.FRAME.FBW))
					new_size.x /= 2;
				else
					new_size.y /= 2;
			}
		}

		// We still need to make sure the dimensions of the targets match.
		const int new_w = pcsx2_max_i(new_size.x, pcsx2_max_i(rt ? rt->m_unscaled_size.x : 0, ds ? ds->m_unscaled_size.x : 0));
		const int new_h = pcsx2_max_i(new_size.y, pcsx2_max_i(rt ? rt->m_unscaled_size.y : 0, ds ? ds->m_unscaled_size.y : 0));
		if (rt)
		{
			const u32 old_end_block = rt->m_end_block;
			const bool new_rect = rt->m_valid.rempty();
			const bool new_height = new_h > rt->GetUnscaledHeight();
			const int old_height = rt->m_texture->GetHeight();

			rt->ResizeTexture(new_w, new_h);

			if (!m_texture_shuffle_info && !m_channel_shuffle)
			{
				// if the height cache gave a different size to our final size, we need to check if it needs preloading.
				// Pirates - Legend of the Black Kat starts a draw of 416, but Z is 448 and it preloads the background.
				if (rt->m_drawn_since_read.rempty() && rt->m_dirty.size() > 0 && new_height && (preserve_rt_color || preserve_rt_alpha)) {
					RGBAMask mask;
					mask._u32 = preserve_rt_color ? 0x7 : 0;
					mask.c.a |= preserve_rt_alpha;
					g_texture_cache->AddDirtyRectTarget(rt, GSVector4i(rt->m_valid.x, rt->m_valid.w, rt->m_valid.z, new_h), rt->m_TEX0.PSM, rt->m_TEX0.TBW, mask);
					g_texture_cache->GetTargetSize(rt->m_base_block, rt->m_TEX0.TBW, rt->m_TEX0.PSM, 0, new_h);
				}

				rt->ResizeValidity(rt->GetUnscaledRect());
				rt->ResizeDrawn(rt->GetUnscaledRect());
			}

			const GSVector4i update_rect = m_r.rintersect(GSVector4i::loadh(new_size));
			// Limit to 2x the vertical height of the resolution (for double buffering)
			rt->UpdateValidity(update_rect, can_update_size || (m_r.w <= (resolution.y * 2) && !m_texture_shuffle_info));
			rt->UpdateDrawn(update_rect, can_update_size || (m_r.w <= (resolution.y * 2) && !m_texture_shuffle_info));
			// Probably changing to double buffering, so invalidate any old target that was next to it.
			// This resolves an issue where the PCRTC will find the old target in FMV's causing flashing.
			// Grandia Xtreme, Onimusha Warlord.
			if (!new_rect && new_height && old_end_block != rt->m_end_block)
			{
				old_rt = g_texture_cache->FindTargetOverlap(rt, GSTextureCache::RenderTarget, m_cached_ctx.FRAME.PSM);

				if (old_rt && old_rt != rt && GSUtil::HasSharedBits(old_rt->m_TEX0.PSM, rt->m_TEX0.PSM))
				{
					const int copy_width = (old_rt->m_texture->GetWidth()) > (rt->m_texture->GetWidth()) ? (rt->m_texture->GetWidth()) : old_rt->m_texture->GetWidth();
					const int copy_height = (old_rt->m_texture->GetHeight()) > (rt->m_texture->GetHeight() - old_height) ? (rt->m_texture->GetHeight() - old_height) : old_rt->m_texture->GetHeight();

					// Invalidate has been moved to after DrawPrims(), because we might kill the current sources' backing.
					g_gs_device->CopyRect(old_rt->m_texture, rt->m_texture, GSVector4i(0, 0, copy_width, copy_height), 0, old_height);
					preserve_rt_color = true;
				}
				else
				{
					old_rt = nullptr;
				}
			}
		}
		if (ds)
		{
			const u32 old_end_block = ds->m_end_block;
			const bool new_rect = ds->m_valid.rempty();
			const bool new_height = new_h > ds->GetUnscaledHeight();
			const int old_height = ds->m_texture->GetHeight();

			ds->ResizeTexture(new_w, new_h);

			if (!m_texture_shuffle_info && !m_channel_shuffle)
			{
				ds->ResizeValidity(ds->GetUnscaledRect());
				ds->ResizeDrawn(ds->GetUnscaledRect());
			}

			// Limit to 2x the vertical height of the resolution (for double buffering)
			ds->UpdateValidity(m_r, can_update_size || m_r.w <= (resolution.y * 2));
			ds->UpdateDrawn(m_r, can_update_size || m_r.w <= (resolution.y * 2));

			if (!new_rect && new_height && old_end_block != ds->m_end_block)
			{
				old_ds = g_texture_cache->FindTargetOverlap(ds, GSTextureCache::DepthStencil, m_cached_ctx.ZBUF.PSM);

				if (old_ds && old_ds != ds && GSUtil::HasSharedBits(old_ds->m_TEX0.PSM, ds->m_TEX0.PSM))
				{
					const int copy_width = (old_ds->m_texture->GetWidth()) > (ds->m_texture->GetWidth()) ? (ds->m_texture->GetWidth()) : old_ds->m_texture->GetWidth();
					const int copy_height = (old_ds->m_texture->GetHeight()) > (ds->m_texture->GetHeight() - old_height) ? (ds->m_texture->GetHeight() - old_height) : old_ds->m_texture->GetHeight();

					g_gs_device->CopyRect(old_ds->m_texture, ds->m_texture, GSVector4i(0, 0, copy_width, copy_height), 0, old_height);
					preserve_depth = true;
				}
				else
					old_ds = nullptr;
			}
		}
	}
	else
	{
		// RT and DS sizes need to match, even if we're not doing any resizing.
		const int new_w = pcsx2_max_i(rt ? rt->m_unscaled_size.x : 0, ds ? ds->m_unscaled_size.x : 0);
		const int new_h = pcsx2_max_i(rt ? rt->m_unscaled_size.y : 0, ds ? ds->m_unscaled_size.y : 0);
		if (rt)
			rt->ResizeTexture(new_w, new_h);
		if (ds)
			ds->ResizeTexture(new_w, new_h);
	}

	d->draw_can_update_size = can_update_size;
	d->draw_old_rt = old_rt;
	d->draw_old_ds = old_ds;
	d->draw_preserve_rt_color = preserve_rt_color;
	d->draw_preserve_depth = preserve_depth;
	d->draw_resolution.x = resolution.x;
	d->draw_resolution.y = resolution.y;
}

extern "C" void ref_draw_resize(gs_renderer_hw* r, gs_hw_draw_start* d) { ref_DrawResize(r, d); }
