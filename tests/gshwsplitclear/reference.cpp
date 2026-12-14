/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWSplitClear.c replaces (GSRendererHW's
 * TryToResolveSinglePageFramebuffer, IsSplitClearActive,
 * IsStartingSplitClear, ContinueSplitClear, CheckNextDrawForSplitClear,
 * FinishSplitClear and HandleManualDeswizzle, with the inline wrappers of
 * GSRendererHW.h and GSTextureCache.h they call), cut as they were at
 * 093da3853 and kept as they were: the methods made free functions of the
 * C state, the state's own reached through GSState, the renderer's
 * through the C view, the wrappers over the C functions (driver.c's
 * stand-ins). Generated; not edited. */
#include <math.h>
#include <stdlib.h>
#include "common/Pcsx2Defs.h"
#include "common/MathUtils.h"
#include "GS/GSVector.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSState.h"
#include "GS/GSPCRTC.h"
#include "GS/GSDepthAddress.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSHWShuffle.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCDisplay.h"
#include "GS/Renderers/HW/GSTCTargetFind.h"

enum ClearType
{
	NotClear = 0,
	NormalClear,
	ClearWithDraw
};

/* the texture cache's wrappers, as GSTextureCache.h had them */
struct RefTC : gs_tc
{
	typedef gs_tc_target Target;
	enum { RenderTarget = GS_TC_RENDER_TARGET, DepthStencil = GS_TC_DEPTH_STENCIL };
	gs_fast_list** dst_lists() const { return const_cast<gs_fast_list**>(lists); }
	Target* GetTargetWithSharedBits(u32 BP, u32 PSM) const
	{
		return static_cast<Target*>(gs_tc_target_with_shared_bits(dst_lists(), BP, PSM));
	}
	void InvalidateVideoMemType(int type, u32 bp, u32 write_psm = PSMCT32, u32 write_fbmsk = 0, bool dirty_only = false,
		const Target* keep = nullptr)
	{
		gs_tc_invalidate_type(gs_tc_drop_env_of(this), type, bp, write_psm, write_fbmsk, dirty_only, keep);
	}
};
#define g_texture_cache (static_cast<RefTC*>(g_tc))

/* the renderer's wrappers, as GSRendererHW.h had them, of the C view */
struct RefHW
{
	gs_renderer_hw* r;
	gs_renderer_hw* AsC() const { return r; }
	ClearType IsConstantDirectWriteMemClear() { return (ClearType)gs_hw_constant_direct_write_mem_clear(AsC()); }	u32 GetConstantDirectWriteMemClearColor() const { return gs_hw_constant_clear_color(AsC()); }	bool IsDiscardingDstColor() { return gs_hw_is_discarding_dst_color(AsC()); }	void SetNewFRAME(u32 bp, u32 bw, u32 psm) { gs_hw_set_new_frame(AsC(), bp, bw, psm); }	void SetNewZBUF(u32 bp, u32 psm) { gs_hw_set_new_zbuf(AsC(), bp, psm); }	static GSVector4i GetDrawRectForPages(u32 bw, u32 psm, u32 num_pages)
	{
		GSVector4i r;
		gs_hw_draw_rect_for_pages(bw, psm, num_pages, r.v);
		return r;
	}
	void ReplaceVerticesWithSprite(const GSVector4i& unscaled_rect, const GSVector4i& unscaled_uv_rect,
		const GSVector2i& unscaled_size, const GSVector4i& scissor)
	{
		gs_hw_replace_vertices_with_sprite_uv(AsC(), reinterpret_cast<const gs_recti*>(&unscaled_rect),
			reinterpret_cast<const gs_recti*>(&unscaled_uv_rect), reinterpret_cast<const gs_point*>(&unscaled_size),
			reinterpret_cast<const gs_recti*>(&scissor));
	}
	void ReplaceVerticesWithSprite(const GSVector4i& unscaled_rect, const GSVector2i& unscaled_size)
	{
		gs_hw_replace_vertices_with_sprite(AsC(), reinterpret_cast<const gs_recti*>(&unscaled_rect),
			reinterpret_cast<const gs_point*>(&unscaled_size));
	}
};

/* the renderer's own, through the C view; the state's through GSState */
#define REF_SELF GSState& S = *static_cast<GSState*>(&r_->gs); RefHW H = {r_}; (void)S; (void)H;
typedef GSState::NoGapsType NoGapsType;
#define DIRTY_REG_FRAME GSState::DIRTY_REG_FRAME
#define PRIM S.PRIM
#define m_vt S.m_vt
#define m_vertex S.m_vertex
#define m_index S.m_index
#define m_context S.m_context
#define m_env S.m_env
#define m_backed_up_ctx S.m_backed_up_ctx
#define m_r S.m_r
#define m_mem S.m_mem
#define m_dirty_gs_regs S.m_dirty_gs_regs
#define m_primitive_covers_without_gaps S.m_primitive_covers_without_gaps
#define m_cached_ctx (r_->hw.m_cached_ctx)
#define m_split_clear_start (r_->hw.m_split_clear_start)
#define m_split_clear_start_Z (r_->hw.m_split_clear_start_Z)
#define m_split_clear_pages (r_->hw.m_split_clear_pages)
#define m_split_clear_color (r_->hw.m_split_clear_color)
#define IsConstantDirectWriteMemClear() H.IsConstantDirectWriteMemClear()
#define GetConstantDirectWriteMemClearColor() H.GetConstantDirectWriteMemClearColor()
#define IsDiscardingDstColor() H.IsDiscardingDstColor()
#define SetNewFRAME(a, b, c) H.SetNewFRAME(a, b, c)
#define SetNewZBUF(a, b) H.SetNewZBUF(a, b)
#define ReplaceVerticesWithSprite H.ReplaceVerticesWithSprite
#define GetDrawRectForPages RefHW::GetDrawRectForPages

static bool ref_CheckNextDrawForSplitClear(gs_renderer_hw* r_, const GSVector4i& r, u32* pages_covered_by_this_draw);
#define CheckNextDrawForSplitClear(a, b) ref_CheckNextDrawForSplitClear(r_, a, b)

static bool ref_TryToResolveSinglePageFramebuffer(gs_renderer_hw* r_, GIFRegFRAME& FRAME, bool only_next_draw)
{
	REF_SELF
	const u32 start_bp = gs_frame_block_for_memory(&FRAME, m_mem.m_vm_bytes);
	u32 new_bw = FRAME.FBW;
	u32 new_psm = FRAME.PSM;

	if (m_backed_up_ctx >= 0)
	{
		const GSDrawingContext& next_ctx = m_env.CTXT[m_backed_up_ctx];
		if (next_ctx.FRAME.FBW != new_bw)
		{
			// Using it as a target/Z next (Superman Returns).
			if (start_bp == gs_frame_block_for_memory(&next_ctx.FRAME, m_mem.m_vm_bytes))
			{
				new_bw = next_ctx.FRAME.FBW;
				new_psm = next_ctx.FRAME.PSM;
			}
			else if (start_bp == gs_zbuf_block_for_memory(&next_ctx.ZBUF, m_mem.m_vm_bytes))
				new_bw = next_ctx.FRAME.FBW;
		}

		// Might be using it as a texture next (NARC).
		if (new_bw <= 1 && next_ctx.TEX0.TBP0 == start_bp && new_bw != next_ctx.TEX0.TBW)
		{
			new_bw = next_ctx.TEX0.TBW;
			new_psm = next_ctx.TEX0.PSM;
		}
	}

	if (!only_next_draw)
	{
		// Try for an exiting target at the start BP. (Tom & Jerry)
		if (new_bw <= 1)
		{
			RefTC::Target* tgt = g_texture_cache->GetTargetWithSharedBits(start_bp, new_psm);
			if (!tgt)
			{
				// Try with Z or FRAME (whichever we're not using).
				tgt = g_texture_cache->GetTargetWithSharedBits(start_bp, new_psm ^ 0x30);
			}
			if (tgt && ((start_bp + (m_split_clear_pages * GS_BLOCKS_PER_PAGE)) - 1) <= tgt->m_end_block)
			{
				new_bw = tgt->m_TEX0.TBW;
				new_psm = tgt->m_TEX0.PSM;
			}
		}

		// Still bad FBW? Fall back to the resolution hack (Brave),
		// when the display has a height to go by.
		const GSVector2i fb_size = S.PCRTCDisplays.GetFramebufferSize(-1);
		if (new_bw <= 1 && fb_size.y > 0)
		{
			// Framebuffer is likely to be read as 16bit later, so we will need to double the width if the write is 32bit.
			const bool double_width =
				GSLocalMemory::m_psm[new_psm].bpp == 32 && S.PCRTCDisplays.GetFramebufferBitDepth() == 16;
			u32 width =
				ceilf(static_cast<float>(m_split_clear_pages * GSLocalMemory::m_psm[new_psm].pgs.y) / fb_size.y) *
				64;
			width = pcsx2_max_u((width * (double_width ? 2 : 1)), static_cast<u32>(fb_size.x));
			new_bw = (width + 63) / 64;
		}
	}

	if (new_bw <= 1)
		return false;

	FRAME.FBW = new_bw;
	FRAME.PSM = new_psm;
	return true;
}

#define TryToResolveSinglePageFramebuffer(f, o) ref_TryToResolveSinglePageFramebuffer(r_, f, o)

static bool ref_IsSplitClearActive(gs_renderer_hw* r_)
{
	REF_SELF
	return (m_split_clear_pages != 0);
}

static bool ref_IsStartingSplitClear(gs_renderer_hw* r_)
{
	REF_SELF
	// Shouldn't have gaps.
	if (m_vt.m_eq.rgba != 0xFFFF || (!m_cached_ctx.ZBUF.ZMSK && !m_vt.m_eq.z) || m_primitive_covers_without_gaps != NoGapsType::FullCover)
		return false;

	// Limit to only single page wide tall draws for now. Too many false positives otherwise (e.g. NFSU).
	if (m_context->FRAME.FBW > 1 || m_r.height() < 1024)
		return false;

	u32 pages_covered;
	if (!CheckNextDrawForSplitClear(m_r, &pages_covered))
		return false;

	m_split_clear_start = m_cached_ctx.FRAME;
	m_split_clear_start_Z = m_cached_ctx.ZBUF;
	m_split_clear_pages = pages_covered;
	m_split_clear_color = GetConstantDirectWriteMemClearColor();

	// Remove any targets which are directly at the start.
	if (IsDiscardingDstColor())
	{
		const u32 bp = gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes);
		g_texture_cache->InvalidateVideoMemType(RefTC::RenderTarget, bp, m_cached_ctx.FRAME.PSM);
		g_texture_cache->InvalidateVideoMemType(RefTC::DepthStencil, bp, m_cached_ctx.FRAME.PSM);
	}

	return true;
}

static bool ref_ContinueSplitClear(gs_renderer_hw* r_)
{
	REF_SELF
	// Should be a mem clear type draw.
	if (!IsConstantDirectWriteMemClear())
		return false;

	// Shouldn't have gaps.
	if (m_vt.m_eq.rgba != 0xFFFF || (!m_cached_ctx.ZBUF.ZMSK && !m_vt.m_eq.z) || m_primitive_covers_without_gaps != NoGapsType::FullCover)
		return false;

	// Remove any targets which are directly at the start, since we checked this draw in the last.
	if (IsDiscardingDstColor())
	{
		const u32 bp = gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes);
		g_texture_cache->InvalidateVideoMemType(RefTC::RenderTarget, bp, m_cached_ctx.FRAME.PSM);
		g_texture_cache->InvalidateVideoMemType(RefTC::DepthStencil, bp, m_cached_ctx.FRAME.PSM);
	}

	// Check next draw.
	u32 pages_covered;
	const bool skip = CheckNextDrawForSplitClear(m_r, &pages_covered);

	// We might've found the end, but this draw still counts.
	m_split_clear_pages += pages_covered;
	return skip;
}

static bool ref_CheckNextDrawForSplitClear(gs_renderer_hw* r_, const GSVector4i& r, u32* pages_covered_by_this_draw)
{
	REF_SELF
	const u32 end_block = m_mem.GetEndBlockAddressForMemory(gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, r);
	if (pages_covered_by_this_draw)
	{
		if (end_block < gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes))
			*pages_covered_by_this_draw = ((((gs_depth_block_mask(m_mem.m_vm_bytes) + 1u) - end_block) + gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes)) + (GS_BLOCKS_PER_PAGE)) / GS_BLOCKS_PER_PAGE;
		else
			*pages_covered_by_this_draw = ((end_block - gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes)) + (GS_BLOCKS_PER_PAGE)) / GS_BLOCKS_PER_PAGE;
	}

	// must be changing FRAME
	if (m_backed_up_ctx < 0 || (m_dirty_gs_regs & (1u << DIRTY_REG_FRAME)) == 0)
		return false;

	// rect width should match the FBW (page aligned)
	if (r.width() != m_cached_ctx.FRAME.FBW * 64)
		return false;

	// next FBP should point to the end of the rect
	const GSDrawingContext& next_ctx = m_env.CTXT[m_backed_up_ctx];
	if (gs_frame_block_for_memory(&next_ctx.FRAME, m_mem.m_vm_bytes) != ((end_block + 1) & gs_depth_block_mask(m_mem.m_vm_bytes)) ||
		m_context->TEX0.U64 != next_ctx.TEX0.U64 ||
		m_context->TEX1.U64 != next_ctx.TEX1.U64 || m_context->CLAMP.U64 != next_ctx.CLAMP.U64 ||
		m_context->TEST.U64 != next_ctx.TEST.U64 || ((m_context->FRAME.U64 ^ next_ctx.FRAME.U64) & (~0x1FF)) != 0 ||
		((m_context->ZBUF.U64 ^ next_ctx.ZBUF.U64) & (~0x1FF)) != 0)
	{
		return false;
	}

	// check ZBP if we're doing Z too
	if (!m_cached_ctx.ZBUF.ZMSK && m_cached_ctx.FRAME.FBP != gs_zbuf_page_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes))
	{
		const u32 end_z_block = m_mem.GetEndBlockAddressForMemory(
			gs_zbuf_block_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes), m_cached_ctx.FRAME.FBW, m_cached_ctx.ZBUF.PSM, r);
		if (gs_zbuf_block_for_memory(&next_ctx.ZBUF, m_mem.m_vm_bytes) != ((end_z_block + 1) & gs_depth_block_mask(m_mem.m_vm_bytes)))
			return false;
	}

	return true;
}

static void ref_FinishSplitClear(gs_renderer_hw* r_)
{
	REF_SELF
	// If this was a tall single-page draw, try to get a better BW from somewhere.
	if (m_split_clear_start.FBW <= 1 && m_split_clear_pages >= 16) // 1024 high
		TryToResolveSinglePageFramebuffer(m_split_clear_start, false);

	SetNewFRAME(gs_frame_block_for_memory(&m_split_clear_start, m_mem.m_vm_bytes), m_split_clear_start.FBW, m_split_clear_start.PSM);
	SetNewZBUF(m_split_clear_start_Z.Block(), m_split_clear_start_Z.PSM);
	ReplaceVerticesWithSprite(
		GetDrawRectForPages(m_split_clear_start.FBW, m_split_clear_start.PSM, m_split_clear_pages), GSVector2i(1, 1));
	m_split_clear_start.U64 = 0;
	m_split_clear_start_Z.U64 = 0;
	m_split_clear_pages = 0;
	m_split_clear_color = 0;
}

static void ref_HandleManualDeswizzle(gs_renderer_hw* r_)
{
	REF_SELF
	if (!m_vt.m_eq.z)
		return;

	// Check if it's doing manual deswizzling first (draws are 32x16), if they are, check if the Z is flat, if not,
	// we're gonna have to get creative and swap around the quandrants, but that's a TODO.
	GSVertex* v = &m_vertex.buff[0];

	// Check for page quadrant and compare it to the quadrant from the verts, if it doesn't match then we need to do correction.
	const GSVector2i page_quadrant = GSVector2i(GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs) / 2;

	if (PRIM->FST)
	{
		for (u32 i = 0; i < m_index.tail; i += 2)
		{
			const u32 index_first = m_index.buff[i];
			const u32 index_last = m_index.buff[i + 1];

			if ((abs((v[index_last].U) - (v[index_first].U)) >> 4) != page_quadrant.x || (abs((v[index_last].V) - (v[index_first].V)) >> 4) != page_quadrant.y)
				return;
		}
	}
	else
	{
		for (u32 i = 0; i < m_index.tail; i += 2)
		{
			const u32 index_first = m_index.buff[i];
			const u32 index_last = m_index.buff[i + 1];

			// No texel delta can be computed from a Q of zero or NaN, so
			// the quadrant cannot be confirmed and the deswizzle is not
			// taken. The conversion below would otherwise be undefined on
			// the infinity or NaN it would produce, and answer differently
			// per host.
			if (!q_is_usable(v[index_first].RGBAQ.Q) || !q_is_usable(v[index_last].RGBAQ.Q))
				return;

			// The distance is taken in float and then saturated, because a
			// usable Q still leaves S/Q free to land past what an s32
			// holds, and the most negative s32 has no absolute value.
			const u32 x = (u32)f32_to_s32_sat(fabsf(((v[index_last].ST.S / v[index_last].RGBAQ.Q) * (1 << m_context->TEX0.TW)) - ((v[index_first].ST.S / v[index_first].RGBAQ.Q) * (1 << m_context->TEX0.TW))));
			const u32 y = (u32)f32_to_s32_sat(fabsf(((v[index_last].ST.T / v[index_last].RGBAQ.Q) * (1 << m_context->TEX0.TH)) - ((v[index_first].ST.T / v[index_first].RGBAQ.Q) * (1 << m_context->TEX0.TH))));

			if (x != (u32)page_quadrant.x || y != (u32)page_quadrant.y)
				return;
		}
	}

	GSVector4i tex_rect = GSVector4i(m_vt.m_min.t.x, m_vt.m_min.t.y, m_vt.m_max.t.x, m_vt.m_max.t.y);
	ReplaceVerticesWithSprite(m_r, tex_rect, GSVector2i(1 << m_cached_ctx.TEX0.TW, 1 << m_cached_ctx.TEX0.TH), m_context->scissor.in);
}

extern "C" bool ref_try_resolve(gs_renderer_hw* r, GIFRegFRAME* FRAME, bool only_next_draw)
{
	return ref_TryToResolveSinglePageFramebuffer(r, *FRAME, only_next_draw);
}
extern "C" bool ref_is_split_clear_active(gs_renderer_hw* r) { return ref_IsSplitClearActive(r); }
extern "C" bool ref_is_starting_split_clear(gs_renderer_hw* r) { return ref_IsStartingSplitClear(r); }
extern "C" bool ref_continue_split_clear(gs_renderer_hw* r) { return ref_ContinueSplitClear(r); }
extern "C" bool ref_check_next_draw(gs_renderer_hw* r, const int rc[4], u32* pages)
{
	return ref_CheckNextDrawForSplitClear(r, GSVector4i(rc[0], rc[1], rc[2], rc[3]), pages);
}
extern "C" void ref_finish_split_clear(gs_renderer_hw* r) { ref_FinishSplitClear(r); }
extern "C" void ref_handle_manual_deswizzle(gs_renderer_hw* r) { ref_HandleManualDeswizzle(r); }
