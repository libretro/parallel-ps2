/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWDrawTargets.c replaces (the fourth part of
 * GSRendererHW::Draw: the sprite snapped, the targets' size and scale,
 * the colour and depth targets), cut as it was at 058a79491 and kept as
 * it was: made a free function of the C state that takes the earlier
 * parts' locals and hands its own on, the state's own reached through
 * GSState, the renderer's through the C view, its wrappers over the C
 * functions (driver.c's stand-ins), as GSRendererHW.h and
 * GSTextureCache.h had them. Generated; not edited. */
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
#include "patch_manager/patch_manager.h"

typedef GSState::NoGapsType NoGapsType;
enum ClearType { NotClear = GS_HW_NOT_CLEAR, NormalClear = GS_HW_NORMAL_CLEAR, ClearWithDraw = GS_HW_CLEAR_WITH_DRAW };

/* the renderer's wrappers, as GSRendererHW.h had them, of the C view */
struct RefHW
{
	gs_renderer_hw* r;
	gs_renderer_hw* AsC() const { return r; }
	bool IsPossibleChannelShuffle() const { return gs_hw_is_possible_channel_shuffle(AsC()); }
	bool IsSampleMapDraw(const GSTextureCache::Source* tex) { return gs_hw_is_sample_map_draw(AsC(), tex); }
	bool MagnifiesTexture() const { return gs_hw_magnifies_texture(AsC()); }
	bool ShuffleKeepsLayout() const { return gs_hw_shuffle_keeps_layout(AsC()); }
	float GetUpscaleMultiplier() { return GSConfig.UpscaleMultiplier; }
	float GetTextureScaleFactor() { return gs_renderer_hw_texture_scale_factor(AsC()); }
	int IsScalingDraw(GSTextureCache::Source* src, bool no_gaps) { return gs_hw_is_scaling_draw(AsC(), src, no_gaps); }
	bool IsDiscardingDstRGB() { return gs_hw_is_discarding_dst_rgb(AsC()); }
	bool IsDiscardingDstAlpha() const { return gs_hw_is_discarding_dst_alpha(AsC()); }
	u32 GetConstantDirectWriteMemClearColor() const { return gs_hw_constant_clear_color(AsC()); }
	u32 GetConstantDirectWriteMemClearDepth() const { return gs_hw_constant_clear_depth(AsC()); }
	bool TryGSMemClear(bool no_rt, bool preserve_rt, bool invalidate_rt, u32 rt_end_bp, bool no_ds,
		bool preserve_z, bool invalidate_z, u32 ds_end_bp)
	{
		return gs_hw_try_gs_mem_clear(AsC(), no_rt, preserve_rt, invalidate_rt, rt_end_bp, no_ds, preserve_z, invalidate_z, ds_end_bp);
	}
	void CleanupDraw(bool invalidate_temp_src) { gs_hw_cleanup_draw(AsC(), invalidate_temp_src); }
	GSVector2i GetValidSize(const GSTextureCache::Source* tex = nullptr)
	{
		int sz[2];
		gs_hw_get_valid_size(AsC(), tex, sz);
		return GSVector2i(sz[0], sz[1]);
	}
	GSVector2i GetTargetSize(const GSTextureCache::Source* tex = nullptr, const bool can_expand = true)
	{
		int sz[2];
		gs_hw_get_target_size(AsC(), tex, can_expand, sz);
		return GSVector2i(sz[0], sz[1]);
	}
};

/* the renderer's own, through the C view; the state's through GSState */
#define REF_SELF GSState& S = *static_cast<GSState*>(&r_->gs); RefHW H = {r_}; (void)S; (void)H;
#define m_vt S.m_vt
#define m_context S.m_context
#define m_draw_env S.m_draw_env
#define m_mem S.m_mem
#define m_r S.m_r
#define m_r_no_scissor S.m_r_no_scissor
#define m_channel_shuffle S.m_channel_shuffle
#define m_process_texture S.m_process_texture
#define m_downscale_source S.m_downscale_source
#define m_primitive_covers_without_gaps S.m_primitive_covers_without_gaps
#define PCRTCDisplays S.PCRTCDisplays
#define s_n GSState::s_n
#define GetAlphaMinMax() S.GetAlphaMinMax()
#define IsPossibleChannelShuffle() H.IsPossibleChannelShuffle()
#define IsSampleMapDraw H.IsSampleMapDraw
#define MagnifiesTexture() H.MagnifiesTexture()
#define ShuffleKeepsLayout() H.ShuffleKeepsLayout()
#define GetUpscaleMultiplier() H.GetUpscaleMultiplier()
#define GetTextureScaleFactor() H.GetTextureScaleFactor()
#define IsScalingDraw H.IsScalingDraw
#define IsDiscardingDstRGB() H.IsDiscardingDstRGB()
#define IsDiscardingDstAlpha() H.IsDiscardingDstAlpha()
#define GetConstantDirectWriteMemClearColor() H.GetConstantDirectWriteMemClearColor()
#define GetConstantDirectWriteMemClearDepth() H.GetConstantDirectWriteMemClearDepth()
#define TryGSMemClear H.TryGSMemClear
#define CleanupDraw H.CleanupDraw
#define GetValidSize H.GetValidSize
#define GetTargetSize H.GetTargetSize
#define AsC() r_
#define m_cached_ctx (*static_cast<GSHWCachedCtx*>(&r_->hw.m_cached_ctx))
#define m_texture_shuffle_info (r_->hw.m_texture_shuffle_info)
#define m_split_texture_shuffle_pages (r_->hw.m_split_texture_shuffle_pages)
#define m_field_rows (r_->hw.m_field_rows)
#define m_last_channel_shuffle_fbp (r_->hw.m_last_channel_shuffle_fbp)
#define m_last_channel_shuffle_tbw (r_->hw.m_last_channel_shuffle_tbw)
#define m_last_channel_shuffle_pgs (r_->hw.m_last_channel_shuffle_pgs)
#define m_last_channel_shuffle_end_block (r_->hw.m_last_channel_shuffle_end_block)
#define g_texture_cache (static_cast<GSTextureCache*>(g_tc))

static bool ref_DrawTargets(gs_renderer_hw* r_, gs_hw_draw_start* d)
{
	REF_SELF
	GSTextureCache::Source* src = static_cast<GSTextureCache::Source*>(d->draw_src);
	const u32 fm = d->draw_fm;
	const bool no_rt = d->draw_no_rt;
	const bool no_ds = d->draw_no_ds;
	const bool draw_sprite_tex = d->draw_sprite_tex;
	const ClearType is_possible_mem_clear = static_cast<ClearType>(d->draw_mem_clear);
	const bool not_writing_to_all = d->draw_not_writing_to_all;
	const bool preserve_depth = d->draw_preserve_depth;
	const u32 frame_end_bp = d->draw_frame_end_bp;
	bool tex_is_rt = d->draw_tex_is_rt;
	bool preserve_rt_rgb = d->draw_preserve_rt_rgb;
	bool preserve_rt_alpha = d->draw_preserve_rt_alpha;
	bool preserve_rt_color = d->draw_preserve_rt_color;
	const bool force_preload = d->draw_force_preload;

	/* A scaled sprite covers the native pixels the GS covers (see
	 * SnapSpriteEdges): a fraction of a native pixel at its edges is a
	 * seam between passes over the screen, and on the game's own art it
	 * shows texels the GS steps over (a sprite minified from its texture,
	 * its edge at a field's half line). The shuffles are told apart by
	 * their sprites' exact shape and keep it; a shuffle reads a target or
	 * the frame itself, so an 8-bit sprite reading the game's own art from
	 * memory is not one, whatever its shape. A read of a target keeps
	 * what the Normal half-pixel offset (moving the draw) and the Special
	 * ones (realigning its coordinates) do for it. A snapped sprite is
	 * drawn without the offsets that move a draw (see SetupIA). */
	if (m_vt.m_primclass == GS_SPRITE_CLASS && GetUpscaleMultiplier() > 1.0f && !GSConfig.UserHacks_MergePPSprite &&
		!((GSConfig.UserHacks_HalfPixelOffset == GS_HPO_NORMAL || GSConfig.UserHacks_HalfPixelOffset == GS_HPO_SPECIAL ||
			  GSConfig.UserHacks_HalfPixelOffset == GS_HPO_SPECIAL_AGGRESSIVE) &&
			src && src->m_target) &&
		!(IsPossibleChannelShuffle() && (!src || src->m_target || gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) == m_cached_ctx.TEX0.TBP0)) &&
		!(src && GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].bpp == 16 && GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].bpp == 16))
	{
		/* A field shown whole: a sprite that takes more texel rows than it
		 * has lines gives the rows in between to the lines drawn between
		 * the field's. Its edges then sit on half lines and the sample map
		 * takes native pixels half a line tall, the second row of them
		 * reading what the field half a line down would. */
		m_field_rows = lrps2_patch_fields_shown_whole && S.PRIM->TME && IsSampleMapDraw(src) &&
			(m_vt.m_max.t.y - m_vt.m_min.t.y) > 1.5f * (m_vt.m_max.p.y - m_vt.m_min.p.y);
		/* Magnifying through the filter, where the shader does not take the
		 * native taps (an indexed read takes them magnified too). */
		gs_hw_snap_sprite_edges(AsC(), S.PRIM->TME && m_vt.IsLinear() && MagnifiesTexture() && !(src && src->m_palette),
			src && src->m_target && GSLocalMemory::m_psm[src->m_TEX0.PSM].fmt < 2);
		m_r_no_scissor = m_r;
		m_r = m_r.rintersect(m_context->scissor.in);
	}

	// Urban Reign trolls by scissoring a draw to a target at 0x0-0x117F to 378x449 which ends up the size being rounded up to 640x480
	// causing the buffer to expand to around 0x1400, which makes a later framebuffer at 0x1180 to fail to be created correctly.
	// We can cheese this by checking if the Z is masked and the resultant colour is going to be black anyway.
	const bool output_black = S.PRIM->ABE && ((m_context->ALPHA.A == 1 && m_context->ALPHA.B == 0 && GetAlphaMinMax().min >= 128) || m_context->ALPHA.IsBlack()) && m_draw_env->COLCLAMP.CLAMP == 1;
	const bool can_expand = !(m_cached_ctx.ZBUF.ZMSK && output_black);

	// Estimate size based on the scissor rectangle and height cache.
	const GSVector2i t_size = GetTargetSize(src, can_expand);
	const GSVector4i t_size_rect = GSVector4i::loadh(t_size);

	// Ensure draw rect is clamped to framebuffer size. Necessary for updating valid area.
	const GSVector4i unclamped_draw_rect = m_r;
	// Don't clamp on shuffle, the height cache may troll us with the REAL height.
	if (!m_texture_shuffle_info && m_split_texture_shuffle_pages == 0)
		m_r = m_r.rintersect(t_size_rect);

	float target_scale = GetTextureScaleFactor();
	int scale_draw = IsScalingDraw(src, m_primitive_covers_without_gaps != NoGapsType::GapsFound);
	if (target_scale > 1.0f && scale_draw > 0)
	{
		// 1 == Downscale, so we need to reduce the size of the target also.
		// 2 == Upscale, so likely putting it over the top of the render target.
		if (scale_draw == 1)
		{
			target_scale = 1.0f;
			m_downscale_source = src->m_from_target->GetScale() > 1.0f;
		}
		else
			m_downscale_source = GSConfig.UserHacks_NativeScaling != GS_NATIVE_SCALING_AGGRESSIVE ? false : src->m_from_target->GetScale() > 1.0f; // Bad for GTA + Full Spectrum Warrior, good for Sacred Blaze + Parappa.
	}
	else
	{
		// if it's directly copying keep the scale - Ratchet and clank hits this, stops edge garbage happening.
		// Keep it to small targets of 256 or lower.
		if (scale_draw == -1 && src && src->m_from_target && src->m_from_target->m_downscaled && static_cast<int>(m_cached_ctx.FRAME.FBW * 64) <= (PCRTCDisplays.GetResolution().x >> 1) &&
			(GSVector4i(m_vt.m_min.p).xyxy() == GSVector4i(m_vt.m_min.t).xyxy()).alltrue() && (GSVector4i(m_vt.m_max.p).xyxy() == GSVector4i(m_vt.m_max.t).xyxy()).alltrue())
		{
			target_scale = src->m_from_target->GetScale();
			scale_draw = 1;
		}

		m_downscale_source = false;
	}

	if (IsPossibleChannelShuffle() && src && src->m_from_target && src->m_from_target->GetScale() != target_scale)
		target_scale = src->m_from_target->GetScale();

	// This upscaling hack is for games which construct P8 textures by drawing a bunch of small sprites in C32,
	// then reinterpreting it as P8. We need to keep the off-screen intermediate textures at native resolution,
	// but not propagate that through to the normal render targets. Test Case: Crash Wrath of Cortex.
	if (no_ds && src && !m_channel_shuffle && src->m_from_target && (GSConfig.UserHacks_NativePaletteDraw || (src->m_from_target->m_downscaled && scale_draw <= 1)) && src->m_scale == 1.0f && (src->m_TEX0.PSM == PSMT8 || src->m_base_block == gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes)))
		target_scale = 1.0f;

	if (!m_process_texture && tex_is_rt)
	{
		tex_is_rt = (m_process_texture && m_cached_ctx.TEX0.TBP0 >= gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) &&
					 m_cached_ctx.TEX0.TBP0 < frame_end_bp);
		preserve_rt_rgb = (!no_rt && (!IsDiscardingDstRGB() || not_writing_to_all || tex_is_rt));
		preserve_rt_alpha =
			(!no_rt && (!IsDiscardingDstAlpha() || not_writing_to_all ||
				(tex_is_rt && GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].trbpp != 24)));
		preserve_rt_color = preserve_rt_rgb || preserve_rt_alpha;
	}

	GSTextureCache::Target* rt = nullptr;
	GIFRegTEX0 FRAME_TEX0;
	if (!no_rt)
	{
		// FBW is going to be wrong for channel shuffling into a new target, so take it from the source.
		FRAME_TEX0.U64 = 0;
		FRAME_TEX0.TBP0 = gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes);
		FRAME_TEX0.TBW = (m_channel_shuffle && !ShuffleKeepsLayout()) ? src->m_from_target_TEX0.TBW : m_cached_ctx.FRAME.FBW;
		FRAME_TEX0.PSM = m_cached_ctx.FRAME.PSM;

		// Normally we would use 1024 here to match the clear above, but The Godfather does a 1023x1023 draw instead
		// (very close to 1024x1024, but apparently the GS rounds down..). So, catch that here, we don't want to
		// create that target, because the clear isn't black, it'll hang around and never get invalidated.
		const bool is_large_rect = (t_size.y >= t_size.x) && m_r.w >= 1023 && m_primitive_covers_without_gaps == NoGapsType::FullCover;
		const bool is_clear = is_possible_mem_clear && is_large_rect;
		const bool possible_shuffle = draw_sprite_tex && (((src && src->m_target && src->m_from_target && src->m_from_target->m_32_bits_fmt) &&
															  GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].bpp == 16 && GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].bpp == 16) ||
															 IsPossibleChannelShuffle());

		// Preserve downscaled target when copying directly from a downscaled target, or it's a normal draw using a downscaled target. Clears that are drawing to the target can also preserve size.
		// Of course if this size is different (in width) or this is a shuffle happening, this will be bypassed.
		const bool preserve_downscale_draw = abs(scale_draw) == 1 || (scale_draw == 0 && ((src && src->m_from_target && src->m_from_target->m_downscaled) || is_possible_mem_clear == ClearType::ClearWithDraw));

		rt = g_texture_cache->LookupTarget(FRAME_TEX0, t_size, ((src && src->m_scale != 1) && GSConfig.UserHacks_NativeScaling == GS_NATIVE_SCALING_NORMAL && !possible_shuffle) ? GetTextureScaleFactor() : target_scale, GSTextureCache::RenderTarget, true,
			fm, false, force_preload, preserve_rt_rgb, preserve_rt_alpha, unclamped_draw_rect, possible_shuffle, is_possible_mem_clear && FRAME_TEX0.TBP0 != gs_zbuf_block_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes), GSConfig.UserHacks_NativeScaling != GS_NATIVE_SCALING_OFF && preserve_downscale_draw && is_possible_mem_clear != ClearType::NormalClear,
			nullptr, src ? src->m_from_target : nullptr, gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes));
		if (rt)
			g_texture_cache->SeedSubTargetFromEnclosing(rt);

		// Draw skipped because it was a clear and there was no target.
		if (!rt)
		{
			if (is_clear)
			{
				const bool is_zero_color_clear = (GetConstantDirectWriteMemClearColor() == 0 && !preserve_rt_color);
				const bool is_zero_depth_clear = (GetConstantDirectWriteMemClearDepth() == 0 && !preserve_depth);
				const u32 rt_end_bp = m_mem.GetUnwrappedEndBlockAddressForMemory(
					gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, m_r);
				const u32 ds_end_bp = m_mem.GetUnwrappedEndBlockAddressForMemory(
					gs_zbuf_block_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes), m_cached_ctx.FRAME.FBW, m_cached_ctx.ZBUF.PSM, m_r);
				TryGSMemClear(no_rt, preserve_rt_color, is_zero_color_clear, rt_end_bp,
					no_ds, preserve_depth, is_zero_depth_clear, ds_end_bp);

				CleanupDraw(true);
				return false;
			}

			rt = g_texture_cache->CreateTarget(FRAME_TEX0, t_size, GetValidSize(src), (scale_draw < 0 && is_possible_mem_clear != ClearType::NormalClear) ? src->m_from_target->GetScale() : target_scale, GSTextureCache::RenderTarget, true,
				fm, false, force_preload, preserve_rt_color || possible_shuffle, m_r, src, gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes));
			if (!rt)
			{
				CleanupDraw(true);
				return false;
			}
		}

		if (src && src->m_from_target && src->m_target_direct && src->m_from_target == rt)
		{
			src->m_texture = rt->m_texture;
			src->m_scale = rt->GetScale();
			src->m_unscaled_size = rt->m_unscaled_size;
		}

		target_scale = rt->GetScale();

		// The target might have previously been a C32 format with valid alpha. If we're switching to C24, we need to preserve it.
		preserve_rt_alpha |= (GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].trbpp == 24 && rt->HasValidAlpha());
		preserve_rt_color = preserve_rt_rgb || preserve_rt_alpha;

		if (m_channel_shuffle)
		{
			m_last_channel_shuffle_fbp = rt->m_base_block;
			m_last_channel_shuffle_tbw = rt->m_TEX0.TBW;
			m_last_channel_shuffle_pgs = GSLocalMemory::m_psm[rt->m_TEX0.PSM].pgs;

			// If it's a new target, we don't know where the end is as it's starting on a shuffle, so just do every shuffle following.
			m_last_channel_shuffle_end_block = (rt->m_last_draw >= s_n) ? gs_depth_block_mask(m_mem.m_vm_bytes) : gs_tc_surface_unwrapped_end((const gs_tc_surface*)rt);
		}
	}

	GSTextureCache::Target* ds = nullptr;
	GIFRegTEX0 ZBUF_TEX0;
	const u32 physical_zbuf_bp = gs_zbuf_block_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes);
	if (!no_ds)
	{
		ZBUF_TEX0.U64 = 0;
		ZBUF_TEX0.TBP0 = physical_zbuf_bp;
		ZBUF_TEX0.TBW = (m_channel_shuffle && !ShuffleKeepsLayout()) ? src->m_from_target_TEX0.TBW : m_cached_ctx.FRAME.FBW;
		ZBUF_TEX0.PSM = m_cached_ctx.ZBUF.PSM;

		ds = g_texture_cache->LookupTarget(ZBUF_TEX0, t_size, target_scale, GSTextureCache::DepthStencil,
			m_cached_ctx.DepthWrite(), 0, false, force_preload, preserve_depth, preserve_depth, unclamped_draw_rect, IsPossibleChannelShuffle(), is_possible_mem_clear && physical_zbuf_bp != gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes),
			false, rt, src ? src->m_from_target : nullptr, physical_zbuf_bp);
		if (!ds)
		{
			ds = g_texture_cache->CreateTarget(ZBUF_TEX0, t_size, GetValidSize(src), target_scale, GSTextureCache::DepthStencil,
				true, 0, false, force_preload, preserve_depth, m_r, src, physical_zbuf_bp);
			if (!ds)
			{
				CleanupDraw(true);
				return false;
			}
		}
	}

	d->draw_tex_is_rt = tex_is_rt;
	d->draw_preserve_rt_rgb = preserve_rt_rgb;
	d->draw_preserve_rt_alpha = preserve_rt_alpha;
	d->draw_preserve_rt_color = preserve_rt_color;
	d->draw_t_size.x = t_size.x;
	d->draw_t_size.y = t_size.y;
	d->draw_FRAME_TEX0.U64 = rt ? FRAME_TEX0.U64 : 0;
	d->draw_ZBUF_TEX0.U64 = ds ? ZBUF_TEX0.U64 : 0;
	d->draw_physical_zbuf_bp = physical_zbuf_bp;
	d->draw_rt = rt;
	d->draw_ds = ds;
	return true;
}

extern "C" bool ref_draw_targets(gs_renderer_hw* r, gs_hw_draw_start* d) { return ref_DrawTargets(r, d); }
