/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWDrawPrepare.c replaces (the second part of
 * GSRendererHW::Draw, from the clears found up to the texture), cut as it
 * was at 7abe28c5f and kept as it was: made a free function of the C
 * state that takes the start's locals, says whether the draw goes on and
 * hands its own on, the state's own reached through GSState, the
 * renderer's through the C view, its wrappers over the C functions
 * (driver.c's stand-ins), as GSRendererHW.h and GSTextureCache.h had
 * them. Generated; not edited. */
#include <math.h>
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

typedef GSState::NoGapsType NoGapsType;
enum class CLUTDrawTestResult { NotCLUTDraw = GS_HW_CLUT_DRAW_NONE, CLUTDrawOnCPU = GS_HW_CLUT_DRAW_CPU, CLUTDrawOnGPU = GS_HW_CLUT_DRAW_GPU };
typedef int ClearType;

/* the renderer's wrappers, as GSRendererHW.h had them, of the C view */
struct RefHW
{
	gs_renderer_hw* r;
	gs_renderer_hw* AsC() const { return r; }
	ClearType IsConstantDirectWriteMemClear() { return (ClearType)gs_hw_constant_direct_write_mem_clear(AsC()); }
	bool DetectStripedDoubleClear(bool& no_rt, bool& no_ds) { return gs_hw_detect_striped_double_clear(AsC(), &no_rt, &no_ds); }
	bool DetectDoubleHalfClear(bool& no_rt, bool& no_ds) { return gs_hw_detect_double_half_clear(AsC(), &no_rt, &no_ds); }
	bool DetectRedundantBufferClear(bool& no_rt, bool& no_ds, u32 fm_mask) { return gs_hw_detect_redundant_buffer_clear(AsC(), &no_rt, &no_ds, fm_mask); }
	bool WriteDepthIntoColourMemory(bool no_rt, bool& no_ds) { return gs_hw_write_depth_into_colour_memory(AsC(), no_rt, &no_ds); }
	bool AreAnyPixelsDiscarded() const { return gs_hw_are_any_pixels_discarded(AsC()); }
	bool IsDiscardingDstRGB() { return gs_hw_is_discarding_dst_rgb(AsC()); }
	bool IsDiscardingDstAlpha() const { return gs_hw_is_discarding_dst_alpha(AsC()); }
	CLUTDrawTestResult PossibleCLUTDraw() { return static_cast<CLUTDrawTestResult>(gs_hw_possible_clut_draw(AsC())); }
	CLUTDrawTestResult PossibleCLUTDrawAggressive() { return static_cast<CLUTDrawTestResult>(gs_hw_possible_clut_draw_aggressive(AsC())); }
	bool IsPossibleChannelShuffle() const { return gs_hw_is_possible_channel_shuffle(AsC()); }
	bool IsChannelShuffleIdentity(bool position) const { return gs_hw_is_channel_shuffle_identity(AsC(), position); }
	bool IsPageCopy() const { return gs_hw_is_page_copy(AsC()); }
	bool IsSplitClearActive() const { return gs_hw_is_split_clear_active(AsC()); }
	bool IsStartingSplitClear() { return gs_hw_is_starting_split_clear(AsC()); }
	bool ContinueSplitClear() { return gs_hw_continue_split_clear(AsC()); }
	void FinishSplitClear() { gs_hw_finish_split_clear(AsC()); }
	bool DrawWithinPage(u32 psm) const { return gs_hw_draw_within_page(AsC(), psm); }
	void OffsetDraw(s32 fbp_offset, s32 zbp_offset, s32 xoffset, s32 yoffset) { gs_hw_offset_draw(AsC(), fbp_offset, zbp_offset, xoffset, yoffset); }
	void SetNewFRAME(u32 bp, u32 bw, u32 psm) { gs_hw_set_new_frame(AsC(), bp, bw, psm); }
	void SetNewZBUF(u32 bp, u32 psm) { gs_hw_set_new_zbuf(AsC(), bp, psm); }
	GSVector4i GetSplitTextureShuffleDrawRect() const
	{
		GSVector4i r;
		gs_hw_split_texture_shuffle_draw_rect(AsC(), r.v);
		return r;
	}
	bool NextDrawMatchesShuffle() const { return gs_hw_next_draw_matches_shuffle(AsC()); }
	void CleanupDraw(bool invalidate_temp_src) { gs_hw_cleanup_draw(AsC(), invalidate_temp_src); }
	bool TryToResolveSinglePageFramebuffer(GIFRegFRAME& FRAME, bool only_next_draw)
	{
		return gs_hw_try_to_resolve_single_page_framebuffer(AsC(), &FRAME, only_next_draw);
	}
	static GSVector4i GetDrawRectForPages(u32 bw, u32 psm, u32 num_pages)
	{
		GSVector4i r;
		gs_hw_draw_rect_for_pages(bw, psm, num_pages, r.v);
		return r;
	}
	void ReplaceVerticesWithSprite(const GSVector4i& unscaled_rect, const GSVector2i& unscaled_size)
	{
		gs_hw_replace_vertices_with_sprite(AsC(), reinterpret_cast<const gs_recti*>(&unscaled_rect),
			reinterpret_cast<const gs_point*>(&unscaled_size));
	}
	u32 GetConstantDirectWriteMemClearColor() const { return gs_hw_constant_clear_color(AsC()); }
	u32 GetConstantDirectWriteMemClearDepth() const { return gs_hw_constant_clear_depth(AsC()); }
	bool TryGSMemClear(bool no_rt, bool preserve_rt, bool invalidate_rt, u32 rt_end_bp, bool no_ds,
		bool preserve_z, bool invalidate_z, u32 ds_end_bp)
	{
		return gs_hw_try_gs_mem_clear(AsC(), no_rt, preserve_rt, invalidate_rt, rt_end_bp, no_ds, preserve_z, invalidate_z, ds_end_bp);
	}
	GSVector2i GetValidSize(const GSTextureCache::Source* tex = nullptr)
	{
		int sz[2];
		gs_hw_get_valid_size(AsC(), tex, sz);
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
#define m_primitive_covers_without_gaps S.m_primitive_covers_without_gaps
#define CalculatePrimitiveCoversWithoutGaps() S.CalculatePrimitiveCoversWithoutGaps()
#define IsConstantDirectWriteMemClear() H.IsConstantDirectWriteMemClear()
#define DetectStripedDoubleClear H.DetectStripedDoubleClear
#define DetectDoubleHalfClear H.DetectDoubleHalfClear
#define DetectRedundantBufferClear H.DetectRedundantBufferClear
#define WriteDepthIntoColourMemory H.WriteDepthIntoColourMemory
#define AreAnyPixelsDiscarded() H.AreAnyPixelsDiscarded()
#define IsDiscardingDstRGB() H.IsDiscardingDstRGB()
#define IsDiscardingDstAlpha() H.IsDiscardingDstAlpha()
#define PossibleCLUTDraw() H.PossibleCLUTDraw()
#define PossibleCLUTDrawAggressive() H.PossibleCLUTDrawAggressive()
#define IsPossibleChannelShuffle() H.IsPossibleChannelShuffle()
#define IsChannelShuffleIdentity H.IsChannelShuffleIdentity
#define IsPageCopy() H.IsPageCopy()
#define IsSplitClearActive() H.IsSplitClearActive()
#define IsStartingSplitClear() H.IsStartingSplitClear()
#define ContinueSplitClear() H.ContinueSplitClear()
#define FinishSplitClear() H.FinishSplitClear()
#define DrawWithinPage H.DrawWithinPage
#define OffsetDraw H.OffsetDraw
#define SetNewFRAME H.SetNewFRAME
#define SetNewZBUF H.SetNewZBUF
#define GetSplitTextureShuffleDrawRect() H.GetSplitTextureShuffleDrawRect()
#define NextDrawMatchesShuffle() H.NextDrawMatchesShuffle()
#define CleanupDraw H.CleanupDraw
#define TryToResolveSinglePageFramebuffer H.TryToResolveSinglePageFramebuffer
#define GetDrawRectForPages RefHW::GetDrawRectForPages
#define ReplaceVerticesWithSprite H.ReplaceVerticesWithSprite
#define GetConstantDirectWriteMemClearColor() H.GetConstantDirectWriteMemClearColor()
#define GetConstantDirectWriteMemClearDepth() H.GetConstantDirectWriteMemClearDepth()
#define TryGSMemClear H.TryGSMemClear
#define GetValidSize H.GetValidSize
#define SwPrimRender (r_->hw.SwPrimRender)
#define AsC() r_
#define m_conf (*reinterpret_cast<GSHWDrawConfig*>(&r_->hw.m_conf))
#define m_cached_ctx (*static_cast<GSHWCachedCtx*>(&r_->hw.m_cached_ctx))
#define m_texture_shuffle_info (r_->hw.m_texture_shuffle_info)
#define m_channel_shuffle_partial (r_->hw.m_channel_shuffle_partial)
#define m_channel_shuffle_page_copy (r_->hw.m_channel_shuffle_page_copy)
#define m_last_channel_shuffle_fbmsk (r_->hw.m_last_channel_shuffle_fbmsk)
#define m_scissor_moved (r_->hw.m_scissor_moved)
#define m_split_texture_shuffle_pages (r_->hw.m_split_texture_shuffle_pages)
#define m_split_texture_shuffle_pages_high (r_->hw.m_split_texture_shuffle_pages_high)
#define m_split_texture_shuffle_start_FBP (r_->hw.m_split_texture_shuffle_start_FBP)
#define m_split_texture_shuffle_start_TBP (r_->hw.m_split_texture_shuffle_start_TBP)
#define m_split_texture_shuffle_fbw (r_->hw.m_split_texture_shuffle_fbw)
#define g_texture_cache (static_cast<GSTextureCache*>(g_tc))

static bool ref_DrawPrepare(gs_renderer_hw* r_, gs_hw_draw_start* d)
{
	REF_SELF
	const GSLocalMemory::psm_t& tex_psm = GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM];
	u32 fm = d->draw_fm;
	u32 zm = d->draw_zm;
	const u32 fm_mask = d->draw_fm_mask;
	bool no_rt = d->draw_no_rt;
	bool no_ds = d->draw_no_ds;
	const bool all_depth_tests_pass = d->draw_all_depth_tests_pass;
	(void)fm;
	(void)zm;

	// We want to fix up the context if we're doing a double half clear, regardless of whether we do the CPU fill.
	const ClearType is_possible_mem_clear = IsConstantDirectWriteMemClear();
	if (!GSConfig.UserHacks_DisableSafeFeatures && is_possible_mem_clear)
	{
		if (!DetectStripedDoubleClear(no_rt, no_ds))
			if (!DetectDoubleHalfClear(no_rt, no_ds))
				DetectRedundantBufferClear(no_rt, no_ds, fm_mask);
	}

	m_process_texture = S.PRIM->TME && !(S.PRIM->ABE && m_context->ALPHA.IsBlack() && !m_cached_ctx.TEX0.TCC) && !(no_rt && (!m_cached_ctx.TEST.ATE || m_cached_ctx.TEST.ATST <= ATST_ALWAYS));

	CalculatePrimitiveCoversWithoutGaps();

	if (WriteDepthIntoColourMemory(no_rt, no_ds) && no_rt)
		return false;

	const bool not_writing_to_all =(m_primitive_covers_without_gaps != NoGapsType::FullCover || AreAnyPixelsDiscarded() || !all_depth_tests_pass);
	bool preserve_depth =
		not_writing_to_all || (!no_ds && (!all_depth_tests_pass || !m_cached_ctx.DepthWrite() || m_cached_ctx.TEST.ATE));

	const u32 frame_end_bp = m_mem.GetUnwrappedEndBlockAddressForMemory(gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, m_r);

	// This is a first pass, but it could be disabled further down.
	bool tex_is_rt = (m_process_texture && m_cached_ctx.TEX0.TBP0 >= gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) &&
					  m_cached_ctx.TEX0.TBP0 < frame_end_bp);
	bool preserve_rt_rgb = (!no_rt && (!IsDiscardingDstRGB() || not_writing_to_all || tex_is_rt));
	bool preserve_rt_alpha =
		(!no_rt && (!IsDiscardingDstAlpha() || not_writing_to_all ||
					   (tex_is_rt && GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].trbpp != 24)));
	bool preserve_rt_color = preserve_rt_rgb || preserve_rt_alpha;


	// SW CLUT Render enable.
	bool force_preload = GSConfig.PreloadFrameWithGSData;
	// A draw that renders a palette keeps what it does not cover: the palette
	// is read back from the target it lands in.
	{
		const CLUTDrawTestResult result = (GSConfig.UserHacks_CPUCLUTRender == 2) ? PossibleCLUTDrawAggressive() : PossibleCLUTDraw();
		m_mem.m_clut.ClearDrawInvalidity();
		if (result == CLUTDrawTestResult::CLUTDrawOnCPU && GSConfig.UserHacks_CPUCLUTRender > 0)
		{
			if (SwPrimRender(AsC(), true, true))
				return false;
		}
		else if (result != CLUTDrawTestResult::NotCLUTDraw)
		{
			// Force enable preloading if any of the existing data is needed.
			// e.g. NFSMW only writes the alpha channel, and needs the RGB preloaded.
			force_preload |= preserve_rt_color;
		}
	}

	// A channel shuffle is drawn as a copy of the channel a sprite reads, so
	// only a draw whose sprites read the texels under them (or a page copy's)
	// is one; any other read of the target's bytes is drawn as the GS does.
	if (!m_channel_shuffle && gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) == m_cached_ctx.TEX0.TBP0 &&
		IsPossibleChannelShuffle() && IsChannelShuffleIdentity(!IsPageCopy()))
	{
		// Special post-processing effect
		m_channel_shuffle = true;
		m_channel_shuffle_partial = false;
		m_channel_shuffle_page_copy = false;
		m_last_channel_shuffle_fbmsk = m_context->FRAME.FBMSK;
	}
	else if (IsSplitClearActive())
	{
		if (ContinueSplitClear())
			return false;
		FinishSplitClear();
	}

	// A draw addressed at a page inside a target of the same width is a
	// draw on that target's rows: it goes there, at the page's position,
	// rather than into a target of its own that the buffer never sees. A
	// depth buffer goes along when it is a page of a target the same way.
	if (!no_rt)
	{
		int page_x = 0, page_y = 0, page_in_draw = -1;
		const GSVector2i& fpgs = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs;
		/* The draw's page, when it stays within one: its index in the
		 * draw's own layout, and where that page starts. A shuffle keeps
		 * its addressing: it is told by it, and fetches by position. */
		if (DrawWithinPage(m_cached_ctx.FRAME.PSM) && !IsPossibleChannelShuffle())
			page_in_draw = (m_r.y / fpgs.y) * pcsx2_max_i(m_cached_ctx.FRAME.FBW, 1) + m_r.x / fpgs.x;
		GSTextureCache::Target* owner = g_texture_cache->FindPageOwner(gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, page_x, page_y, page_in_draw);
		if (owner && page_in_draw >= 0)
		{
			page_x -= (m_r.x / fpgs.x) * fpgs.x;
			page_y -= (m_r.y / fpgs.y) * fpgs.y;
		}
		/* A draw on the owner's pages past its width, within its buffer
		 * width, widens it there. */
		if (owner && m_r.x >= 0 && m_r.y >= 0 && page_x + m_r.z > owner->m_unscaled_size.x &&
			page_y + m_r.w <= owner->m_unscaled_size.y)
			g_texture_cache->WidenTarget(owner, page_x + m_r.z);
		if (owner && (m_r.x < 0 || m_r.y < 0 || page_x + m_r.z > owner->m_unscaled_size.x || page_y + m_r.w > owner->m_unscaled_size.y))
			owner = nullptr;
		const u32 blocks = owner ? (gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) - owner->m_base_block) : 0;
		const bool move_depth = owner && !no_ds;
		if (move_depth && (gs_zbuf_block_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes) < blocks || !g_texture_cache->HasTargetAt(gs_zbuf_block_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes) - blocks, owner->m_TEX0.TBW)))
			owner = nullptr;
		if (owner && (page_x != 0 || page_y != 0 || owner->m_TEX0.TBW != m_cached_ctx.FRAME.FBW))
		{
			OffsetDraw(0, 0, page_x, page_y);
			SetNewFRAME(owner->m_base_block, owner->m_TEX0.TBW, m_cached_ctx.FRAME.PSM);
			if (move_depth)
				SetNewZBUF(gs_zbuf_block_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes) - blocks, m_cached_ctx.ZBUF.PSM);
			const GSVector4i offset = GSVector4i(page_x, page_y).xyxy();
			m_r += offset;
			m_r_no_scissor += offset;
			m_context->scissor.in += offset;
			m_vt.m_min.p += GSVector4(offset.x, offset.y, 0, 0);
			m_vt.m_max.p += GSVector4(offset.x, offset.y, 0, 0);
			m_scissor_moved = m_context;
		}
	}

	m_texture_shuffle_info.Disable();

	const bool is_split_texture_shuffle = (m_split_texture_shuffle_pages > 0);
	if (is_split_texture_shuffle)
	{
		// Adjust the draw rectangle to the new page range, so we get the correct fb height.
		const GSVector4i new_r = GetSplitTextureShuffleDrawRect();
		m_r = new_r;

		// Adjust the scissor too, if it's in two parts, this will be wrong.
		m_context->scissor.in = new_r;

		// Fudge FRAME and TEX0 to point to the start of the shuffle.
		m_cached_ctx.TEX0.TBP0 = m_split_texture_shuffle_start_TBP;

		// We correct this again at the end of the split
		SetNewFRAME(m_split_texture_shuffle_start_FBP << 5, m_context->FRAME.FBW, m_cached_ctx.FRAME.PSM);

		// TEX0 may also be just using single width with offsets also, so let's deal with that.
		if (m_split_texture_shuffle_pages > 1 && !NextDrawMatchesShuffle())
		{
			if (m_context->FRAME.FBW != m_split_texture_shuffle_fbw && m_cached_ctx.TEX0.TBW == 1)
			{
				const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM];
				// This is the final draw of the shuffle, so let's fudge the numbers
				// Need to update the final rect as it could be wrong.
				if (m_context->FRAME.FBW == 1 && m_split_texture_shuffle_fbw != m_context->FRAME.FBW)
				{
					m_r.x = 0; // Need to keep the X offset to calculate the shuffle.
					m_r.z = m_split_texture_shuffle_fbw * frame_psm.pgs.x;
					m_r.y = 0;
					m_r.w = pcsx2_min_i(1024U, m_split_texture_shuffle_pages_high * frame_psm.pgs.y); // Max we can shuffle is 1024 (512)

					//Fudge the scissor and frame
					m_context->scissor.in = m_r;

					SetNewFRAME(m_split_texture_shuffle_start_FBP << 5, m_split_texture_shuffle_fbw, m_cached_ctx.FRAME.PSM);
				}

				const int pages = m_split_texture_shuffle_pages + 1;
				const int width = m_split_texture_shuffle_fbw;
				const int height = (pages >= width) ? (pages / width) : 1;
				// We must update the texture size! It will likely be 64x64, which is no good, so let's fudge that.
				m_cached_ctx.TEX0.TW = ceil(log2(static_cast<double>(pcsx2_min_i(1024, width * tex_psm.pgs.x))));
				m_cached_ctx.TEX0.TH = ceil(log2(static_cast<double>(pcsx2_min_i(1024, height * tex_psm.pgs.y))));
				m_cached_ctx.TEX0.TBW = m_split_texture_shuffle_fbw;
			}

			m_vt.m_min.p.x = m_r.x;
			m_vt.m_min.p.y = m_r.y;
			m_vt.m_min.t.x = m_r.x;
			m_vt.m_min.t.y = m_r.y;
			m_vt.m_max.p.x = m_r.z;
			m_vt.m_max.p.y = m_r.w;
			m_vt.m_max.t.x = m_r.z;
			m_vt.m_max.t.y = m_r.w;
		}
	}

	if (!GSConfig.UserHacks_DisableSafeFeatures && is_possible_mem_clear)
	{
		// We'll finish things off later.
		if (IsStartingSplitClear())
		{
			CleanupDraw(false);
			return false;
		}

		// Try to fix large single-page-wide draws.
		bool height_invalid = m_r.w >= 1024;
		if (height_invalid && m_cached_ctx.FRAME.FBW <= 1 &&
			TryToResolveSinglePageFramebuffer(m_cached_ctx.FRAME, true))
		{
			const GSVector2i& pgs = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs;
			ReplaceVerticesWithSprite(
				GetDrawRectForPages(m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, (m_r.w + (pgs.y - 1)) / pgs.y),
				GSVector2i(1, 1));
			height_invalid = false;
		}

		const bool is_zero_color_clear = (GetConstantDirectWriteMemClearColor() == 0 && !preserve_rt_color);
		const bool is_zero_depth_clear = (GetConstantDirectWriteMemClearDepth() == 0 && !preserve_depth);

		// If it's an invalid-sized draw, do the mem clear on the CPU, we don't want to create huge targets.
		// If clearing to zero, don't bother creating the target. Games tend to clear more than they use, wasting VRAM/bandwidth.
		if (is_zero_color_clear || is_zero_depth_clear || height_invalid)
		{
			const u32 rt_end_bp = m_mem.GetUnwrappedEndBlockAddressForMemory(
				gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, m_r);
			const u32 ds_end_bp = m_mem.GetUnwrappedEndBlockAddressForMemory(
				gs_zbuf_block_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes), m_cached_ctx.FRAME.FBW, m_cached_ctx.ZBUF.PSM, m_r);
			// If this is a partial clear of a larger buffer, we can't invalidate the target, since we'll be losing data
			// which only existed on the GPU. Assume a BW change is a new target, though. Test case: Persona 3 shadows.
			GSTextureCache::Target* tgt;
			const bool overwriting_whole_rt =
				(no_rt || height_invalid ||
					(tgt = g_texture_cache->GetExactTarget(gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes), m_cached_ctx.FRAME.FBW,
						 GSTextureCache::RenderTarget, rt_end_bp)) == nullptr ||
					m_r.rintersect(tgt->m_valid).eq(tgt->m_valid));
			const bool overwriting_whole_ds =
				(no_ds || height_invalid ||
					(tgt = g_texture_cache->GetExactTarget(gs_zbuf_block_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes), m_cached_ctx.FRAME.FBW,
						 GSTextureCache::DepthStencil, ds_end_bp)) == nullptr ||
					m_r.rintersect(tgt->m_valid).eq(tgt->m_valid));

			if (overwriting_whole_rt && overwriting_whole_ds &&
				TryGSMemClear(no_rt, preserve_rt_color, is_zero_color_clear, rt_end_bp,
					no_ds, preserve_depth, is_zero_depth_clear, ds_end_bp))
			{
				// Since we're not creating a target here, if this is the first draw to the target, it's not going
				// to be in the height cache, and we might create a smaller size target. We also need to record
				// it for HW moves (e.g. Devil May Cry subtitles).
				if (!height_invalid)
				{
					const GSVector2i target_size = GetValidSize(nullptr);
					if (!no_rt && is_zero_color_clear)
					{
						g_texture_cache->GetTargetSize(gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM,
							target_size.x, target_size.y);
					}
					if (!no_ds && is_zero_depth_clear)
					{
						g_texture_cache->GetTargetSize(gs_zbuf_block_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes), m_cached_ctx.FRAME.FBW, m_cached_ctx.ZBUF.PSM,
							target_size.x, target_size.y);
					}
				}

				CleanupDraw(false);
				return false;
			}
		}
	}

	d->draw_no_rt = no_rt;
	d->draw_no_ds = no_ds;
	d->draw_mem_clear = is_possible_mem_clear;
	d->draw_not_writing_to_all = not_writing_to_all;
	d->draw_preserve_depth = preserve_depth;
	d->draw_frame_end_bp = frame_end_bp;
	d->draw_tex_is_rt = tex_is_rt;
	d->draw_preserve_rt_rgb = preserve_rt_rgb;
	d->draw_preserve_rt_alpha = preserve_rt_alpha;
	d->draw_preserve_rt_color = preserve_rt_color;
	d->draw_force_preload = force_preload;
	return true;
}

extern "C" bool ref_draw_prepare(gs_renderer_hw* r, gs_hw_draw_start* d) { return ref_DrawPrepare(r, d); }
