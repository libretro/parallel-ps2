/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWClut.c replaces (GSRendererHW's HasEEUpload,
 * PossibleCLUTDraw and PossibleCLUTDrawAggressive, with the inline
 * wrappers of GSTextureCache.h and GSRendererHW.h they call), cut as they
 * were at 56049c2b7 and kept as they were: the methods made free
 * functions of the C state, the state's own reached through GSState, the
 * renderer's through the C view, the wrappers over the C functions
 * (driver.c's stand-ins). Generated; not edited. */
#include <math.h>
#include <string.h>
#include "common/Pcsx2Defs.h"
#include "GS/GSVector.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSState.h"
#include "GS/GSUtil.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCSurface.h"
#include "GS/Renderers/HW/GSTCTargetFind.h"
#include "GS/Renderers/HW/GSTCTargetOps.h"
#include "GS/Renderers/HW/GSTCTranslate.h"
#include "GS/Renderers/Common/GSDirtyRect.h"

/* the texture cache's wrappers, as GSTextureCache.h had them */
struct RefTC : gs_tc
{
	typedef gs_tc_target Target;
	struct SurfaceOffset
	{
		bool is_valid;
		GSVector4i b2a_offset;  // B to A offset in B coords.
	};
	Target* FindOverlappingTarget(u32 BP, u32 end_bp) const
	{
		return static_cast<Target*>(gs_tc_find_overlapping_range(dst_lists(), BP, end_bp));
	}
	Target* FindOverlappingTarget(u32 BP, u32 BW, u32 PSM, GSVector4i rc) const
	{
		return FindOverlappingTarget(BP, gs_psm_end_block_unwrapped(BP, BW, PSM, rc.z, rc.w));
	}
	static SurfaceOffset SurfaceOffsetFrom(const gs_tc_surface_offset& so)
	{
		SurfaceOffset r;
		r.is_valid = so.is_valid;
		r.b2a_offset = GSVector4i(so.b2a[0], so.b2a[1], so.b2a[2], so.b2a[3]);
		return r;
	}
	SurfaceOffset SurfaceOffsetOf(u32 a_bp, u32 a_bw, u32 a_psm, const GSVector4i& a_r, u32 b_bp, u32 b_bw, u32 b_psm, const GSVector4i& b_r)
	{
		const gs_tc_area a = {a_psm, a_bp, a_bw, {a_r.x, a_r.y, a_r.z, a_r.w}};
		const gs_tc_area b = {b_psm, b_bp, b_bw, {b_r.x, b_r.y, b_r.z, b_r.w}};
		return SurfaceOffsetFrom(gs_tc_surface_offset_find(&offsets, &a, &b));
	}

	gs_fast_list** dst_lists() const { return const_cast<gs_fast_list**>(lists); }
};
#define g_texture_cache (static_cast<RefTC*>(g_tc))

struct RefHW
{
	enum class CLUTDrawTestResult
	{
		NotCLUTDraw,
		CLUTDrawOnCPU,
		CLUTDrawOnGPU,
	};
};
typedef RefHW::CLUTDrawTestResult CLUTDrawTestResult;

/* the renderer's own, through the C view; the state's through GSState */
#define REF_SELF GSState& S = *static_cast<GSState*>(&r_->gs); (void)S;
typedef GSState::GSUploadQueue GSUploadQueue;
typedef GSState::NoGapsType NoGapsType;
#define s_n gs_state_n
#define DrawTransfers() S.DrawTransfers()
#define DrawTransferCount() S.DrawTransferCount()
#define GetTextureMinMax S.GetTextureMinMax
#define PRIM S.PRIM
#define m_vt S.m_vt
#define m_context S.m_context
#define m_regs S.m_regs
#define m_mem S.m_mem
#define m_process_texture S.m_process_texture
#define m_channel_shuffle S.m_channel_shuffle
#define m_cached_ctx (r_->hw.m_cached_ctx)
#define m_texture_shuffle_info (r_->hw.m_texture_shuffle_info)
#define AsC() r_
static inline void ref_InvalidateLocalMem(gs_renderer_hw* r_, const GIFRegBITBLTBUF& BITBLTBUF, const GSVector4i& r, bool clut = false)
{
	gs_hw_invalidate_local_mem(AsC(), &BITBLTBUF, r.v, clut);
}
#define InvalidateLocalMem(b, x) ref_InvalidateLocalMem(r_, b, x)

static bool ref_has_ee_upload_(gs_renderer_hw* r_, GSVector4i r)
{
	REF_SELF
	const GSUploadQueue* const transfers = DrawTransfers();
	for (u32 n = 0; n < DrawTransferCount(); n++)
	{
		const GSUploadQueue* const iter = &transfers[n];
		if (iter->draw == (s_n - 1) && iter->blit.DBP == m_cached_ctx.TEX0.TBP0 && GSUtil::HasSharedBits(iter->blit.DPSM, m_cached_ctx.TEX0.PSM))
		{
			GSVector4i rect = r;

			if (!GSUtil::HasCompatibleBits(iter->blit.DPSM, m_cached_ctx.TEX0.PSM))
			{
				rect = g_texture_cache->SurfaceOffsetOf(iter->blit.DBP, iter->blit.DBW, iter->blit.DPSM, iter->rect,
					m_cached_ctx.TEX0.TBP0, m_cached_ctx.TEX0.TBW, m_cached_ctx.TEX0.PSM, r).b2a_offset;
			}
			if (rect.rintersect(r).eq(r))
				return true;
		}
	}
	return false;
}

#define HasEEUpload(x) ref_has_ee_upload_(r_, x)

static CLUTDrawTestResult ref_PossibleCLUTDraw(gs_renderer_hw* r_)
{
	REF_SELF
	// No shuffles.
	if (m_channel_shuffle || m_texture_shuffle_info)
		return CLUTDrawTestResult::NotCLUTDraw;

	// Keep the draws simple, no alpha testing, blending, mipmapping, Z writes, and make sure it's flat.
	const bool fb_only = m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.GetAFAIL(m_cached_ctx.FRAME.PSM) == AFAIL_FB_ONLY && m_cached_ctx.TEST.ATST == ATST_NEVER;

	// No Z writes, unless it's points, then it's quite likely to be a palette and they left it on.
	if (!m_cached_ctx.ZBUF.ZMSK && !fb_only && !(m_vt.m_primclass == GS_POINT_CLASS))
		return CLUTDrawTestResult::NotCLUTDraw;

	// Make sure it's flat.
	if (m_vt.m_eq.z != 0x1)
		return CLUTDrawTestResult::NotCLUTDraw;

	// No mipmapping, please never be any mipmapping...
	if (m_context->TEX1.MXL)
		return CLUTDrawTestResult::NotCLUTDraw;

	// Writing to the framebuffer for output. We're not interested. - Note: This stops NFS HP2 Busted screens working, but they're glitchy anyway
	// what NFS HP2 really needs is a kind of shuffle with mask, 32bit target is interpreted as 16bit and masked.
	if ((m_regs->DISP[0].DISPFB.Block() == gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes)) || (m_regs->DISP[1].DISPFB.Block() == gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes)) ||
		(m_process_texture && ((m_regs->DISP[0].DISPFB.Block() == m_cached_ctx.TEX0.TBP0) || (m_regs->DISP[1].DISPFB.Block() == m_cached_ctx.TEX0.TBP0)) && !(m_mem.m_clut.IsInvalid() & 2)))
		return CLUTDrawTestResult::NotCLUTDraw;

	// Ignore large render targets, make sure it's staying in page width.
	if (m_process_texture && (m_cached_ctx.FRAME.FBW != 1 && m_cached_ctx.TEX0.TBW == m_cached_ctx.FRAME.FBW))
		return CLUTDrawTestResult::NotCLUTDraw;

	// Hopefully no games draw a CLUT with a CLUT, that would be evil, most likely a channel shuffle.
	if (m_process_texture && GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].pal > 0)
		return CLUTDrawTestResult::NotCLUTDraw;

	const GSLocalMemory::psm_t& psm = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM];

	// Make sure the CLUT formats are matching.
	if (GSLocalMemory::m_psm[m_mem.m_clut.GetCLUTCPSM()].bpp != psm.bpp)
		return CLUTDrawTestResult::NotCLUTDraw;

	// Max size for a CLUT/Current page size.
	constexpr float min_clut_width = 7.0f;
	constexpr float min_clut_height = 1.0f;
	const float page_width = static_cast<float>(psm.pgs.x);
	const float page_height = static_cast<float>(psm.pgs.y);

	// If the coordinates aren't starting within the page, it's likely not a CLUT draw.
	if (floor(m_vt.m_min.p.x) < 0 || floor(m_vt.m_min.p.y) < 0 || floor(m_vt.m_min.p.x) > page_width || floor(m_vt.m_min.p.y) > page_height)
		return CLUTDrawTestResult::NotCLUTDraw;

	// Make sure it's a division of 8 in width to avoid bad draws. Points will go from 0-7 inclusive, but sprites etc will do 0-16 exclusive.
	int draw_divder_match = false;
	const int valid_sizes[] = {8, 16, 32, 64};

	for (int i = 0; i < 4; i++)
	{
		draw_divder_match = ((m_vt.m_primclass == GS_POINT_CLASS) ? ((static_cast<int>(m_vt.m_max.p.x + 1) & ~1) == valid_sizes[i]) : (static_cast<int>(m_vt.m_max.p.x) == valid_sizes[i]));

		if (draw_divder_match)
			break;
	}
	// Make sure it's kinda CLUT sized, at least. Be wary, it can draw a line at a time (Guitar Hero - Metallica)
	// Driver Parallel Lines draws a bunch of CLUT's at once, ending up as a 64x256 draw, very annoying.
	const float draw_width = (m_vt.m_max.p.x - m_vt.m_min.p.x);
	const float draw_height = (m_vt.m_max.p.y - m_vt.m_min.p.y);
	const bool valid_size = ((draw_width >= min_clut_width || draw_height >= min_clut_height))
							&& (((draw_width < page_width && draw_height <= page_height) || (draw_width == page_width)) && draw_divder_match); // Make sure draw is multiples of 8 wide (AC5 midetection).

	// Make sure the draw hits the next CLUT and it's marked as invalid (kind of a sanity check).
	// We can also allow draws which are of a sensible size within the page, as they could also be CLUT draws (or gradients for the CLUT).
	if (!valid_size)
		return CLUTDrawTestResult::NotCLUTDraw;

	if (m_process_texture)
	{
		// If we're using a texture to draw our CLUT/whatever, we need the GPU to write back dirty data we need.
		const GSVector4i r = GetTextureMinMax(m_cached_ctx.TEX0, m_cached_ctx.CLAMP, m_vt.IsLinear(), false).coverage;

		// A palette the GPU draws from a target is read back from the GPU, so
		// the draw stays there rather than download the target to run on the CPU.
		if (HasEEUpload(r))
			return CLUTDrawTestResult::CLUTDrawOnCPU;

		RefTC::Target* tgt = g_texture_cache->FindOverlappingTarget(
			m_cached_ctx.TEX0.TBP0, m_cached_ctx.TEX0.TBW, m_cached_ctx.TEX0.PSM, r);
		if (tgt)
		{
			gs_tc_target_rt_alpha(tgt, false); /* (Target::UnscaleRTAlpha) */
			bool is_dirty = false;
			for (const GSDirtyRect& rc : tgt->m_dirty)
			{
				if (!rc.GetDirtyRect(m_cached_ctx.TEX0, false).rintersect(r).rempty())
				{
					is_dirty = true;
					break;
				}
			}
			if (!is_dirty)
				return CLUTDrawTestResult::CLUTDrawOnGPU;
		}

		// Drawn on the CPU, the draw reads local memory, which needs the
		// target's data first.
		if (GSConfig.UserHacks_CPUCLUTRender > 0)
		{
			GIFRegBITBLTBUF BITBLTBUF = {};
			BITBLTBUF.SBP = m_cached_ctx.TEX0.TBP0;
			BITBLTBUF.SBW = m_cached_ctx.TEX0.TBW;
			BITBLTBUF.SPSM = m_cached_ctx.TEX0.PSM;

			InvalidateLocalMem(BITBLTBUF, r);
		}
	}

	return CLUTDrawTestResult::CLUTDrawOnCPU;
}

// Slight more aggressive version that kinda YOLO's it if the draw is anywhere near the CLUT or is point/line (providing it's not too wide of a draw and a few other parameters.
// This is pretty much tuned for the Sega Model 2 games, which draw a huge gradient, then pick lines out of it to make up CLUT's for about 4000 draws...
static CLUTDrawTestResult ref_PossibleCLUTDrawAggressive(gs_renderer_hw* r_)
{
	REF_SELF
	// Avoid any shuffles.
	if (m_channel_shuffle || m_texture_shuffle_info)
		return CLUTDrawTestResult::NotCLUTDraw;

	// Keep the draws simple, no alpha testing, blending, mipmapping, Z writes, and make sure it's flat.
	if (m_cached_ctx.TEST.ATE)
		return CLUTDrawTestResult::NotCLUTDraw;

	if (PRIM->ABE)
		return CLUTDrawTestResult::NotCLUTDraw;

	if (m_context->TEX1.MXL)
		return CLUTDrawTestResult::NotCLUTDraw;

	if (m_cached_ctx.FRAME.FBW != 1)
		return CLUTDrawTestResult::NotCLUTDraw;

	if (!m_cached_ctx.ZBUF.ZMSK)
		return CLUTDrawTestResult::NotCLUTDraw;

	if (m_vt.m_eq.z != 0x1)
		return CLUTDrawTestResult::NotCLUTDraw;

	if (!((m_vt.m_primclass == GS_POINT_CLASS || m_vt.m_primclass == GS_LINE_CLASS) || ((m_mem.m_clut.GetCLUTCBP() >> 5) >= m_cached_ctx.FRAME.FBP && (m_cached_ctx.FRAME.FBP + 1U) >= (m_mem.m_clut.GetCLUTCBP() >> 5) && m_vt.m_primclass == GS_SPRITE_CLASS)))
		return CLUTDrawTestResult::NotCLUTDraw;

	// Avoid invalidating anything here, we just want to avoid the thing being drawn on the GPU.
	return CLUTDrawTestResult::CLUTDrawOnCPU;
}

extern "C" bool ref_has_ee_upload(gs_renderer_hw* r, const int rc[4])
{
	return ref_has_ee_upload_(r, GSVector4i(rc[0], rc[1], rc[2], rc[3]));
}
extern "C" int ref_possible_clut_draw(gs_renderer_hw* r) { return (int)ref_PossibleCLUTDraw(r); }
extern "C" int ref_possible_clut_draw_aggressive(gs_renderer_hw* r) { return (int)ref_PossibleCLUTDrawAggressive(r); }
