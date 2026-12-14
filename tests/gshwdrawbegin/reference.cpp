/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWDrawBegin.c replaces (the start of
 * GSRendererHW::Draw, up to the draw's rect), cut as it was at 93e922f5b
 * and kept as it was: made a free function of the C state that says
 * whether the draw goes on and hands on its locals, the state's own
 * reached through GSState, the renderer's through the C view, its
 * wrappers over the C functions (driver.c's stand-ins), as
 * GSRendererHW.h, GSTextureCache.h and GSDevice.h had them. Generated;
 * not edited. */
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
#include "patch_manager/ridge_racer_v/render.h"

/* the renderer's wrappers, as GSRendererHW.h had them, of the C view */
struct RefHW
{
	gs_renderer_hw* r;
	gs_renderer_hw* AsC() const { return r; }
	void RestoreScissor() { gs_hw_restore_scissor(AsC()); }
	bool IsBadFrame() { return gs_renderer_hw_is_bad_frame(AsC()); }
	bool IsPossibleChannelShuffle() const { return gs_hw_is_possible_channel_shuffle(AsC()); }
	bool IsChannelShuffleIdentity(bool position) const { return gs_hw_is_channel_shuffle_identity(AsC(), position); }
	bool ChannelShuffleCovered() const { return gs_hw_channel_shuffle_covered(AsC()); }
	void VRDepthDrawn(u32 fbp, u32 zbp, u32 zpsm) { gs_hw_vr_depth_drawn(AsC(), fbp, zbp, zpsm); }
	void VRColorDrawn(u32 fbp) { gs_hw_vr_color_drawn(AsC(), fbp); }
	bool IsRTWritten() { return gs_hw_is_rt_written(AsC()); }
	bool IsDepthAlwaysPassing() { return gs_hw_is_depth_always_passing(AsC()); }
	float GetTextureScaleFactor() { return gs_renderer_hw_texture_scale_factor(AsC()); }
	bool CanUseSwPrimRender(bool no_rt, bool no_ds, bool draw_sprite_tex)
	{
		return gs_hw_can_use_sw_prim_render(AsC(), no_rt, no_ds, draw_sprite_tex);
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
#define m_present S.m_present
#define m_channel_shuffle S.m_channel_shuffle
#define CalcAlphaMinMax S.CalcAlphaMinMax
#define IsCoverageAlpha() S.IsCoverageAlpha()
#define RestoreScissor() H.RestoreScissor()
#define IsBadFrame() H.IsBadFrame()
#define IsPossibleChannelShuffle() H.IsPossibleChannelShuffle()
#define IsChannelShuffleIdentity H.IsChannelShuffleIdentity
#define ChannelShuffleCovered() H.ChannelShuffleCovered()
#define VRDepthDrawn H.VRDepthDrawn
#define VRColorDrawn H.VRColorDrawn
#define IsRTWritten() H.IsRTWritten()
#define IsDepthAlwaysPassing() H.IsDepthAlwaysPassing()
#define GetTextureScaleFactor() H.GetTextureScaleFactor()
#define CanUseSwPrimRender H.CanUseSwPrimRender
#define SwPrimRender (r_->hw.SwPrimRender)
#define AsC() r_
#define m_conf (*reinterpret_cast<GSHWDrawConfig*>(&r_->hw.m_conf))
#define m_cached_ctx (r_->hw.m_cached_ctx)
#define m_rr5_native_depth_draw (r_->hw.m_rr5_native_depth_draw)
#define m_channel_shuffle_partial (r_->hw.m_channel_shuffle_partial)
#define m_channel_shuffle_page_copy (r_->hw.m_channel_shuffle_page_copy)
#define m_channel_shuffle_written (r_->hw.m_channel_shuffle_written)
#define m_last_channel_shuffle_fbmsk (r_->hw.m_last_channel_shuffle_fbmsk)
#define m_last_channel_shuffle_fbp (r_->hw.m_last_channel_shuffle_fbp)
#define m_last_channel_shuffle_end_block (r_->hw.m_last_channel_shuffle_end_block)
#define m_sprite_edges_snapped (r_->hw.m_sprite_edges_snapped)
#define m_field_rows (r_->hw.m_field_rows)
#define g_texture_cache (static_cast<GSTextureCache*>(g_tc))

static bool ref_DrawBegin(gs_renderer_hw* r_, gs_hw_draw_start* d)
{
	REF_SELF
	// We mess with this state as an optimization, so take a copy and use that instead.
	const GSDrawingContext* context = m_context;
	m_cached_ctx.TEX0 = context->TEX0;
	m_cached_ctx.CLAMP = context->CLAMP;
	m_cached_ctx.TEST = context->TEST;
	m_cached_ctx.FRAME = context->FRAME;
	m_cached_ctx.ZBUF = context->ZBUF;

	RestoreScissor();

	/* Auxiliary menus retain the native Z24 view of the full-height depth. */
	if (GSConfig.RR5DisplayWidth && gs_frame_page_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) < 512 &&
		gs_frame_page_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) != 0 &&
		gs_frame_page_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) != 70 &&
		gs_frame_page_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) != 140 &&
		gs_zbuf_block_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes) == 140u * 32u)
	{
		const u32 full_bp = (512u + 2u * rr5_render_pages(GSConfig.RR5DisplayWidth)) * 32u;
		GSTextureCache::Target* full = g_texture_cache->FindDepthTarget(full_bp);

		GSTextureCache::Target* colour = g_texture_cache->GetExactTarget(full_bp, GSConfig.RR5DisplayWidth == 720 ? 12 : 10, GSTextureCache::RenderTarget, full_bp);
		if (full && colour && colour->m_last_draw > full->m_last_draw)
		{
			g_gs_device->StretchRect(colour->m_texture, GSVector4(0.0f, 0.0f, 1.0f, 1.0f), full->m_texture, GSVector4(0.0f, 0.0f, (float)full->m_texture->GetWidth(), (float)full->m_texture->GetHeight()), ShaderConvert::RGBA8_TO_FLOAT32, false);
			full->m_last_draw = colour->m_last_draw;
		}
		if (full && full->m_texture && full->m_last_draw != m_rr5_native_depth_draw)
		{
			GIFRegTEX0 native;
			native.U64 = 0;
			native.TBP0 = 140u * 32u;
			native.TBW = 10;
			native.PSM = PSMZ24;
			GSTextureCache::Target* dst = g_texture_cache->LookupTarget(native, GSVector2i(640, 224), 1.0f, GSTextureCache::DepthStencil, true);
			if (!dst)
				dst = g_texture_cache->CreateTarget(native, GSVector2i(640, 224), GSVector2i(640, 224), 1.0f, GSTextureCache::DepthStencil, true, 0, false, false);
			if (dst)
			{
				const float scale = full->GetScale();
				const GSVector4 sr(0.0f, 0.0f, (float)GSConfig.RR5DisplayWidth * scale / full->m_texture->GetWidth(), 480.0f * scale / full->m_texture->GetHeight());
				g_gs_device->StretchRect(full->m_texture, sr, dst->m_texture, GSVector4(0, 0, 640, 224), GSConfig.RR5DisplayMode == 2 ? ShaderConvert::RR5_DEPTH_TO_NATIVE : ShaderConvert::DEPTH_COPY, false);
				dst->UpdateValidity(GSVector4i(0, 0, 640, 224));
				m_rr5_native_depth_draw = full->m_last_draw;
			}
		}
	}

	if (IsBadFrame())
		return false;

	// Channel shuffles repeat lots of draws. Get out early if we can.
	if (m_channel_shuffle && !m_channel_shuffle_partial)
	{
		// NFSU2 does consecutive channel shuffles with blending, reducing the alpha channel over time.
		// Fortunately, it seems to change the FBMSK along the way, so this check alone is sufficient.
		// Tomb Raider: Underworld does similar, except with R, G, B in separate palettes, therefore
		// we need to split on those too.
		const bool same_shuffle = IsPossibleChannelShuffle() && IsChannelShuffleIdentity(!m_channel_shuffle_page_copy) && m_last_channel_shuffle_fbmsk == m_context->FRAME.FBMSK &&
								  m_last_channel_shuffle_fbp <= gs_frame_block_for_memory(&m_context->FRAME, m_mem.m_vm_bytes) && m_last_channel_shuffle_end_block > gs_frame_block_for_memory(&m_context->FRAME, m_mem.m_vm_bytes);

		// A draw of the same shuffle is a repeat only where it lands on
		// what was drawn already; the rest of a page, or a later page, is
		// drawn as it comes (the game's two passes over a page cover
		// different rows of it).
		if (same_shuffle && ChannelShuffleCovered())
			return false;
		if (!same_shuffle)
			m_channel_shuffle_written = GSVector4i::zero();
		m_channel_shuffle = false;
	}
	else
		m_channel_shuffle_written = GSVector4i::zero();

	// When the format is 24bit (Z or C), DATE ceases to function.
	// It was believed that in 24bit mode all pixels pass because alpha doesn't exist
	// however after testing this on a PS2 it turns out nothing passes, it ignores the draw.
	if ((m_cached_ctx.FRAME.PSM & 0xF) == PSMCT24 && m_context->TEST.DATE)
		return false;

	// skip alpha test if possible
	// Note: do it first so we know if frame/depth writes are masked
	u32 fm = m_cached_ctx.FRAME.FBMSK;
	u32 zm = (m_cached_ctx.ZBUF.ZMSK || m_cached_ctx.TEST.ZTE == 0 ||
				 (m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.ATST == ZTST_NEVER && m_cached_ctx.TEST.AFAIL != AFAIL_ZB_ONLY)) ?
				 0xffffffffu :
				 0;
	const u32 fm_mask = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk;

	// Note required to compute TryAlphaTest below. So do it now.
	const GSDrawingEnvironment& env = *m_draw_env;
	const GSLocalMemory::psm_t& tex_psm = GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM];
	if (S.PRIM->TME && tex_psm.pal > 0)
	{
		m_mem.m_clut.Read32(m_cached_ctx.TEX0, env.TEXA);
		if (m_mem.m_clut.GetGPUTexture())
			CalcAlphaMinMax(0, 255);
	}

	//  Test if we can optimize Alpha Test as a NOP
	m_cached_ctx.TEST.ATE = m_cached_ctx.TEST.ATE && !S.TryAlphaTest(fm, zm);

	// Need to fix the alpha test, since the alpha will be fixed to 1.0 if ABE is disabled and AA1 is enabled
	// So if it doesn't meet the condition, always fail, if it does, always pass (turn off the test).
	if (IsCoverageAlpha() && m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.ATST > 1)
	{
		const float aref = static_cast<float>(m_cached_ctx.TEST.AREF);
		const int old_ATST = m_cached_ctx.TEST.ATST;
		m_cached_ctx.TEST.ATST = 0;

		switch (old_ATST)
		{
			case ATST_LESS:
				if (128.0f < aref)
					m_cached_ctx.TEST.ATE = false;
				break;
			case ATST_LEQUAL:
				if (128.0f <= aref)
					m_cached_ctx.TEST.ATE = false;
				break;
			case ATST_EQUAL:
				if (128.0f == aref)
					m_cached_ctx.TEST.ATE = false;
				break;
			case ATST_GEQUAL:
				if (128.0f >= aref)
					m_cached_ctx.TEST.ATE = false;
				break;
			case ATST_GREATER:
				if (128.0f > aref)
					m_cached_ctx.TEST.ATE = false;
				break;
			case ATST_NOTEQUAL:
				if (128.0f != aref)
					m_cached_ctx.TEST.ATE = false;
				break;
			default:
				break;
		}
	}

	m_cached_ctx.FRAME.FBMSK = fm;
	m_cached_ctx.ZBUF.ZMSK = zm != 0;

	/* Before anything this draw does to its depth buffer, the clears on
	 * the CPU included: which frame buffer it now holds the depth of. */
	if (m_present.vr_active)
	{
		if (zm == 0)
			VRDepthDrawn(gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes), gs_zbuf_block_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes), m_cached_ctx.ZBUF.PSM);
		if ((fm & fm_mask) != fm_mask)
			VRColorDrawn(gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes));
	}

	// It is allowed to use the depth and rt at the same location. However at least 1 must
	// be disabled. Or the written value must be the same on both channels.
	// 1/ GoW uses a Cd blending on a 24 bits buffer (no alpha)
	// 2/ SuperMan really draws (0,0,0,0) color and a (0) 32-bits depth
	// 3/ 50cents really draws (0,0,0,128) color and a (0) 24 bits depth
	// Note: FF DoC has both buffer at same location but disable the depth test (write?) with ZTE = 0
	bool no_rt = (!IsRTWritten() && !m_cached_ctx.TEST.DATE);
	const bool all_depth_tests_pass = IsDepthAlwaysPassing();
	bool no_ds = (zm != 0 && all_depth_tests_pass) ||
				 // No color or Z being written.
				 (no_rt && zm != 0);

	// No Z test if no z buffer.
	if (no_ds || all_depth_tests_pass)
		m_cached_ctx.TEST.ZTST = ZTST_ALWAYS;

	if (no_rt && no_ds)
		return false;

	// I hate that I have to do this, but some games (like Pac-Man World Rally) troll us by causing a flush with degenerate triangles, so we don't have all available information about the next draw.
	// So we have to check when the next draw happens if our frame has changed or if it's become recursive.
	const bool has_colclip_texture = g_gs_device->GetColorClipTexture() != nullptr;
	if (!no_rt && has_colclip_texture && (m_conf.colclip_frame.FBP != m_cached_ctx.FRAME.FBP || m_conf.colclip_frame.Block() == m_cached_ctx.TEX0.TBP0))
	{
		GIFRegTEX0 FRAME;
		FRAME.TBP0 = m_conf.colclip_frame.Block();
		FRAME.TBW = m_conf.colclip_frame.FBW;
		FRAME.PSM = m_conf.colclip_frame.PSM;

		GSTextureCache::Target* old_rt = g_texture_cache->LookupTarget(FRAME, GSVector2i(1, 1), GetTextureScaleFactor(), GSTextureCache::RenderTarget, true,
			fm, false, false, true, true, GSVector4i(0, 0, 1, 1), true, false, false);

		if (old_rt)
		{
			GSTexture* colclip_texture = g_gs_device->GetColorClipTexture();
			g_gs_device->StretchRect(colclip_texture, GSVector4(m_conf.colclip_update_area) / GSVector4(GSVector4i(colclip_texture->GetSize()).xyxy()), old_rt->m_texture, GSVector4(m_conf.colclip_update_area),
				ShaderConvert::COLCLIP_RESOLVE, false);

			g_gs_device->Recycle(colclip_texture);

			g_gs_device->SetColorClipTexture(nullptr);
		}
	}

	const bool draw_sprite_tex = S.PRIM->TME && (m_vt.m_primclass == GS_SPRITE_CLASS);

	// We trigger the sw prim render here super early, to avoid creating superfluous render targets.
	if (CanUseSwPrimRender(no_rt, no_ds, draw_sprite_tex) && SwPrimRender(AsC(), true, true))
		return false;

	// GS doesn't fill the right or bottom edges of sprites/triangles, and for a pixel to be shaded, the vertex
	// must cross the center. In other words, the range is equal to the floor of coordinates +0.5. Except for
	// the case where the minimum equals the maximum, because at least one pixel is filled per line.
	// Test cases for the math:
	//                                --------------------------------------
	//                                | Position range | Draw Range | Size |
	//                                |       -0.5,0.0 |        0-0 |    1 |
	//                                |       -0.5,0.5 |        0-0 |    1 |
	//                                |            0,1 |        0-0 |    1 |
	//                                |          0,1.5 |        0-1 |    2 |
	//                                |        0.5,1.5 |        1-1 |    1 |
	//                                |       0.5,1.75 |        1-1 |    1 |
	//                                |       0.5,2.25 |        1-1 |    1 |
	//                                |        0.5,2.5 |        1-2 |    2 |
	//                                --------------------------------------
	// A point fills the pixel it rounds to, so the range of points ends one
	// past the last of them, however many there are.
	m_r = GSVector4i(m_vt.m_min.p.upld(m_vt.m_max.p) + GSVector4::cxpr(0.5f));
	if (m_vt.m_primclass == GS_POINT_CLASS)
		m_r += GSVector4i::cxpr(0, 0, 1, 1);
	else
		m_r = m_r.blend8(m_r + GSVector4i::cxpr(0, 0, 1, 1), (m_r.xyxy() == m_r.zwzw()));
	m_sprite_edges_snapped = false;
	m_field_rows = false;
	m_r_no_scissor = m_r;
	m_r = m_r.rintersect(context->scissor.in);

	// Draw is too small, just skip it.
	if (m_r.rempty())
		return false;

	d->draw_fm = fm;
	d->draw_zm = zm;
	d->draw_fm_mask = fm_mask;
	d->draw_no_rt = no_rt;
	d->draw_no_ds = no_ds;
	d->draw_all_depth_tests_pass = all_depth_tests_pass;
	d->draw_sprite_tex = draw_sprite_tex;
	return true;
}

extern "C" bool ref_draw_begin(gs_renderer_hw* r, gs_hw_draw_start* d) { return ref_DrawBegin(r, d); }
