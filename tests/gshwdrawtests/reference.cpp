/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWDrawTests.c replaces (GSRendererHW's
 * CanUseSwPrimRender, OI_BlitFMV, TextureCoversWithoutGapsNotEqual and
 * IsScalingDraw, with the inline wrappers of GSTextureCache.h and
 * GSRendererHW.h they call), cut as they were at 914cdb5d2 and kept as
 * they were: the methods made free functions of the C state, the state's
 * own reached through GSState, the renderer's through the C view, the
 * wrappers over the C functions (driver.c's stand-ins). Generated; not
 * edited. */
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
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCReadback.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCTargetFind.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/Common/GSDirtyRect.h"

/* the source, as GSTextureCache.h's Source has it */
struct RefSource : gs_tc_source
{
	float GetScale() const { return m_scale; }
	const GSTCSourceRegion& GetRegion() const { return m_region; }
	GSVector2i GetRegionSize() const { return m_region.GetSize(m_unscaled_size.x, m_unscaled_size.y); }
};
#define RT(p) reinterpret_cast<const gs_tc_target*>(p)

/* the texture cache's wrappers, as GSTextureCache.h had them */
struct RefTC : gs_tc
{
	typedef gs_tc_target Target;
	typedef RefSource Source;
	gs_fast_list** dst_lists() const { return const_cast<gs_fast_list**>(lists); }
	Target* GetTargetWithSharedBits(u32 BP, u32 PSM) const
	{
		return static_cast<Target*>(gs_tc_target_with_shared_bits(dst_lists(), BP, PSM));
	}
	void Read(Source* t, const GSVector4i& r) { gs_tc_read_source(RB(), t, r.v); }
	void InvalidateVideoMemSubTarget(Target* rt) { gs_tc_drop_sub_targets(this, rt); }
	gs_tc_readback* RB() { return gs_tc_rb_of(this); }
};
#define g_texture_cache (static_cast<RefTC*>(g_tc))

/* the renderer's wrappers, as GSRendererHW.h had them, of the C view */
struct RefHW
{
	gs_renderer_hw* r;
	gs_renderer_hw* AsC() const { return r; }
	bool IsDiscardingDstRGB() { return gs_hw_is_discarding_dst_rgb(AsC()); }
	bool IsDiscardingDstAlpha() const { return gs_hw_is_discarding_dst_alpha(AsC()); }
};

/* the renderer's own, through the C view; the state's through GSState */
#define REF_SELF GSState& S = *static_cast<GSState*>(&r_->gs); RefHW H = {r_}; (void)S; (void)H;
typedef GSState::NoGapsType NoGapsType;
#define m_vt S.m_vt
#define m_vertex S.m_vertex
#define m_index S.m_index
#define m_context S.m_context
#define m_env S.m_env
#define m_r S.m_r
#define m_mem S.m_mem
#define m_process_texture S.m_process_texture
#define m_primitive_covers_without_gaps S.m_primitive_covers_without_gaps
#define PCRTCDisplays S.PCRTCDisplays
#define IsMipMapActive() S.IsMipMapActive()
#define IsMipMapDraw() S.IsMipMapDraw()
#define GetAlphaMinMax() S.GetAlphaMinMax()
#define GetTextureMinMax S.GetTextureMinMax
#define SpriteDrawWithoutGaps() S.SpriteDrawWithoutGaps()
#define IsDiscardingDstRGB() H.IsDiscardingDstRGB()
#define IsDiscardingDstAlpha() H.IsDiscardingDstAlpha()
#define m_cached_ctx (r_->hw.m_cached_ctx)
#define AsC() r_

extern "C" bool ref_can_use_sw_prim_render(gs_renderer_hw* r_, bool no_rt, bool no_ds, bool draw_sprite_tex)
{
	REF_SELF
	if (m_mem.m_vm_bytes == 2u * VM_SIZE)
		return GSConfig.RR5DisplayWidth && gs_renderer_hw_is_low_bank_sprite_data(AsC());

	// Master enable.
	const int bw = GSConfig.UserHacks_CPUSpriteRenderBW;
	const int level = GSConfig.UserHacks_CPUSpriteRenderLevel;

	if (bw == 0)
		return false;

	// We don't ever want to do this when we have a depth buffer, and only for textured sprites.
	if (no_rt || !no_ds || (level == 0 && !draw_sprite_tex))
		return false;

	// Check the size threshold. Spider-man 2 uses a FBW of 32 for some silly reason...
	if (m_cached_ctx.FRAME.FBW > static_cast<u32>(bw) && m_cached_ctx.FRAME.FBW != 32)
		return false;

	// We shouldn't be using mipmapping, and this shouldn't be a blended draw.
	if (level < 2 && (IsMipMapActive() || !S.IsOpaque()))
		return false;

	// Make sure this isn't something we've actually rendered to (e.g. a texture shuffle).
	if (S.PRIM->TME)
	{
		RefTC::Target* src_target = g_texture_cache->GetTargetWithSharedBits(m_cached_ctx.TEX0.TBP0, m_cached_ctx.TEX0.PSM);
		if (src_target)
		{
			// If the EE has written over our sample area, we're fine to do this on the CPU, despite the target.
			if (!src_target->m_dirty.empty())
			{
				const GSVector4i tr(GetTextureMinMax(m_cached_ctx.TEX0, m_cached_ctx.CLAMP, m_vt.IsLinear(), false).coverage);

				const u32 start_bp = m_mem.GetStartBlockAddressForMemory(m_cached_ctx.TEX0.TBP0, m_cached_ctx.TEX0.TBW, m_cached_ctx.TEX0.PSM, tr);
				const u32 end_bp = m_mem.GetEndBlockAddressForMemory(m_cached_ctx.TEX0.TBP0, m_cached_ctx.TEX0.TBW, m_cached_ctx.TEX0.PSM, tr);

				for (GSDirtyRect& rc : src_target->m_dirty)
				{
					const GSVector4i dirty_rect = rc.GetDirtyRect(src_target->m_TEX0, false);
					const u32 dirty_start_bp = m_mem.GetStartBlockAddressForMemory(src_target->m_base_block, src_target->m_TEX0.TBW, src_target->m_TEX0.PSM, dirty_rect);
					const u32 dirty_end_bp = m_mem.GetEndBlockAddressForMemory(src_target->m_base_block, src_target->m_TEX0.TBW, src_target->m_TEX0.PSM, dirty_rect);

					if (start_bp < dirty_end_bp && end_bp > dirty_start_bp)
					{
						if (dirty_start_bp <= start_bp && dirty_end_bp >= end_bp)
							return true;
						else if (GSUtil::HasSameSwizzleBits(m_cached_ctx.TEX0.PSM, src_target->m_TEX0.PSM) || m_primitive_covers_without_gaps == NoGapsType::FullCover)
							return false;
					}
				}
			}
			// Make sure it actually makes sense to use this target as a source, given the formats, and it wouldn't just sample as garbage.
			// We can't rely exclusively on the dirty rect check above, because sometimes the targets are from older frames and too large.
			if (!GSUtil::HasSameSwizzleBits(m_cached_ctx.TEX0.PSM, src_target->m_TEX0.PSM) &&
				(!src_target->m_32_bits_fmt || GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].bpp != 16))
					return true;

			return false;
		}
	}

	if (S.PRIM->ABE && m_vt.m_eq.rgba == 0xffff && !m_context->ALPHA.IsOpaque(GetAlphaMinMax().min, GetAlphaMinMax().max))
	{
		RefTC::Target* rt = g_texture_cache->GetTargetWithSharedBits(gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes), m_cached_ctx.FRAME.PSM);

		if (!rt)
			return true;

		rt = nullptr;
		return false;
	}

	// We can use the sw prim render path!
	return true;
}

static bool ref_OI_BlitFMV(gs_renderer_hw* r_, RefTC::Target* _rt, RefSource* tex, const GSVector4i& r_draw)
{
	REF_SELF
	if (r_draw.w > 1024 && (m_vt.m_primclass == GS_SPRITE_CLASS) && (m_vertex.next == 2) && m_process_texture && !S.PRIM->ABE && tex && !tex->m_target && m_cached_ctx.TEX0.TBW > 0)
	{
		// The draw is done past the RT at the location of the texture. To avoid various upscaling mess
		// We will blit the data from the top to the bottom of the texture manually.

		// Expected memory representation
		// -----------------------------------------------------------------
		// RT (2 half frame)
		// -----------------------------------------------------------------
		// Top of Texture (full height frame)
		//
		// Bottom of Texture (half height frame, will be the copy of Top texture after the draw)
		// -----------------------------------------------------------------

		const int tw = static_cast<int>(1 << m_cached_ctx.TEX0.TW);
		const int th = static_cast<int>(1 << m_cached_ctx.TEX0.TH);

		// Compute the Bottom of texture rectangle
		const int offset = (m_cached_ctx.TEX0.TBP0 - gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes)) / m_cached_ctx.TEX0.TBW;
		GSVector4i r_texture(r_draw);
		r_texture.y -= offset;
		r_texture.w -= offset;

		if (GSTexture* rt = g_gs_device->CreateRenderTarget(tw, th, GSTexture::Format::Color))
		{
			// sRect is the top of texture
			// Need to half pixel offset the dest tex coordinates as draw pixels are top left instead of centre for texel reads.
			const GSVector4 sRect(m_vt.m_min.t.x / tw, m_vt.m_min.t.y / th, m_vt.m_max.t.x / tw, m_vt.m_max.t.y / th);
			const GSVector4 dRect = GSVector4(r_texture) + GSVector4(0.5f);
			const GSVector4i r_full(0, 0, tw, th);

			g_gs_device->CopyRect(tex->m_texture, rt, r_full, 0, 0);
			g_gs_device->StretchRect(tex->m_texture, sRect, rt, dRect, ShaderConvert::COPY, m_vt.IsRealLinear());
			g_gs_device->CopyRect(rt, tex->m_texture, r_full, 0, 0);
			g_gs_device->Recycle(rt);
		}

		// Copy back the texture into the GS mem. I don't know why but it will be
		// reuploaded again later
		g_texture_cache->Read(tex, r_texture.rintersect(tex->m_texture->GetRect()));

		g_texture_cache->InvalidateVideoMemSubTarget(_rt);

		return false; // skip current draw
	}

	// Nothing to see keep going
	return true;
}

// Like PrimitiveCoversWithoutGaps but with texture coordinates.
extern "C" bool ref_texture_covers_without_gaps_not_equal(gs_renderer_hw* r_)
{
	REF_SELF
	if (m_vt.m_primclass != GS_SPRITE_CLASS)
		return false;

	// Simple case: one sprite.
	if (m_index.tail == 2)
		return true;

	const GSVertex* v = &m_vertex.buff[0];
	const int first_dpY = v[1].XYZ.Y - v[0].XYZ.Y;
	const int first_dpX = v[1].XYZ.X - v[0].XYZ.X;
	const int first_dtV = v[1].V - v[0].V;
	const int first_dtU = v[1].U - v[0].U;

	// Horizontal Match.
	if ((first_dpX >> 4) == m_r.z)
	{
		// Borrowed from MergeSprite() modified to calculate heights.
		for (u32 i = 2; i < m_vertex.next; i += 2)
		{
			const int last_tV = v[i - 1].V;
			const int dtV = v[i + 1].V - v[i].V;
			const u32 last_tV_diff = abs(static_cast<int>(v[i].XYZ.Y) - last_tV);
			if (abs(dtV - first_dtV) >= 16 || last_tV_diff >= 16 || last_tV_diff == 0)
				return false;
		}

		return true;
	}

	// Vertical Match.
	if ((first_dpY >> 4) == m_r.w)
	{
		// Borrowed from MergeSprite().
		for (u32 i = 2; i < m_vertex.next; i += 2)
		{
			const int last_tU = v[i - 1].U;
			const int this_start_U = v[i].U;
			const int last_start_U = v[i - 2].U;

			const int  dtU = v[i + 1].U - v[i].U;

			if (this_start_U < last_start_U)
			{
				if (abs(dtU - last_start_U) >= 16 || abs(this_start_U) >= 16)
					return false;
			}
			else
			{
				const u32 last_tU_diff = abs(this_start_U - last_tU);
				if (abs(dtU - first_dtU) >= 16 || last_tU_diff >= 16 || last_tU_diff == 0)
					return false;
			}
		}

		return true;
	}

	return false;
}

static int ref_IsScalingDraw(gs_renderer_hw* r_, RefSource* src, bool no_gaps)
{
	REF_SELF
	if (GSConfig.UserHacks_NativeScaling == GS_NATIVE_SCALING_OFF)
		return 0;

	const GSVector2i draw_size = GSVector2i(m_vt.m_max.p.x - m_vt.m_min.p.x, m_vt.m_max.p.y - m_vt.m_min.p.y);
	/* A perspective texel span can pass what an int holds: saturated, so
	 * every host takes it as the same very large size. */
	const GSVector2i tex_size = GSVector2i(f32_to_s32_sat(m_vt.m_max.t.x - m_vt.m_min.t.x),
		f32_to_s32_sat(m_vt.m_max.t.y - m_vt.m_min.t.y));

	const bool is_target_src = src && src->m_from_target;

	// Try to catch cases of stupid draws like Manhunt and Syphon Filter where they sample a single pixel.
	// Also make sure it's grabbing most of the texture.
	if (tex_size.x == 0 || tex_size.y == 0 || draw_size.x == 0 || draw_size.y == 0 || !is_target_src)
		return 0;

	if (is_target_src && RT(src->m_from_target)->m_downscaled && abs(draw_size.x - tex_size.x) <= 1 && abs(draw_size.y - tex_size.y) <= 1)
		return -1;

	const GSDrawingContext& next_ctx = m_env.CTXT[m_env.PRIM.CTXT];
	const bool next_tex0_is_draw = m_env.PRIM.TME && next_ctx.TEX0.TBP0 == gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) && next_ctx.TEX1.MMAG == 1;
	if (!S.PRIM->TME || (m_context->TEX1.MMAG != 1 && !next_tex0_is_draw) || m_vt.m_primclass < GS_TRIANGLE_CLASS || gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) == m_cached_ctx.TEX0.TBP0 ||
		IsMipMapDraw() || GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].trbpp <= 8)
		return 0;

	// Should usually be 2x but some games like Monster House goes from 512x448 -> 128x128
	const bool is_downscale = m_cached_ctx.TEX0.TBW >= m_cached_ctx.FRAME.FBW && draw_size.x <= (tex_size.x * 0.75f) && draw_size.y <= (tex_size.y * 0.75f);
	// Check we're getting most of the texture and not just stenciling a part of it.
	// Only allow non-bilineared downscales if it's most of the target (misdetections of shadows in Naruto, Transformers etc), otherwise it's fine.
	const GSVector2i tex_size_half = GSVector2i((src->GetRegion().HasX() ? src->GetRegionSize().x : RT(src->m_from_target)->m_valid.width()) / 2, (src->GetRegion().HasY() ? src->GetRegionSize().y : RT(src->m_from_target)->m_valid.height()) / 2);
	const bool possible_downscale = m_context->TEX1.MMAG == 1 || RT(src->m_from_target)->m_downscaled || tex_size.x >= tex_size_half.x || tex_size.y >= tex_size_half.y;

	if (is_downscale && (draw_size.x >= PCRTCDisplays.GetResolution().x || !possible_downscale))
		return 0;

	// Note: the Y-axis arm is intentionally not gated on TBW <= FBW; matches
	// the precedence of the original expression. Changing this is a behavior
	// change that would affect native-scaling heuristics in unknown games.
	const bool is_upscale = (m_cached_ctx.TEX0.TBW <= m_cached_ctx.FRAME.FBW && (draw_size.x / tex_size.x) >= 4) || ((draw_size.y / tex_size.y) >= 4);
	// DMC does a blit in strips with the scissor to keep it inside page boundaries, so that's not technically full coverage
	// but good enough for what we want.
	const bool no_gaps_or_single_sprite = (is_downscale || is_upscale) && (no_gaps || (m_vt.m_primclass == GS_SPRITE_CLASS && SpriteDrawWithoutGaps()));

	const bool dst_discarded = IsDiscardingDstRGB() || IsDiscardingDstAlpha();
	if (no_gaps_or_single_sprite && ((is_upscale && !m_context->ALPHA.IsOpaque()) ||
		(is_downscale && (dst_discarded || (S.PRIM->ABE && m_context->ALPHA.C == 2 && m_context->ALPHA.FIX == 255)))))
		return is_upscale ? 2 : 1;

	return 0;
}

extern "C" bool ref_oi_blit_fmv(gs_renderer_hw* r, gs_tc_target* rt, gs_tc_source* tex, const int r_draw[4])
{
	return ref_OI_BlitFMV(r, rt, static_cast<RefSource*>(tex), GSVector4i(r_draw[0], r_draw[1], r_draw[2], r_draw[3]));
}
extern "C" int ref_is_scaling_draw(gs_renderer_hw* r, const gs_tc_source* src, bool no_gaps)
{
	return ref_IsScalingDraw(r, const_cast<RefSource*>(static_cast<const RefSource*>(src)), no_gaps);
}
