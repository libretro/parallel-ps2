/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWTransfer.c replaces (GSRendererHW's
 * InvalidateVideoMem, InvalidateLocalMem and Move, with GSTextureCache's
 * inline wrappers they call), cut as they were at a306a6023 and kept as
 * they were: the methods made free functions of the C state, the state's
 * own reached through GSState, the renderer's through the C view, the
 * wrappers over the C functions (driver.c's stand-ins). Generated; not
 * edited. */
#include "common/Pcsx2Defs.h"
#include "GS/GSVector.h"
#include "GS/GSLocalMemory.h"
#include "GS/GSState.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/HW/GSTCCache.h"
#include "GS/Renderers/HW/GSTCInvalidate.h"
#include "GS/Renderers/HW/GSTCMove.h"

/* the texture cache's wrappers, as GSTextureCache.h had them */
struct RefTC : gs_tc
{
	typedef gs_tc_target Target;
	void InvalidateVideoMem(const GSOffset& off, const GSVector4i& r, bool target = true, const Target* keep = nullptr, u32 fbmsk = 0)
	{
		gs_tc_invalidate_write(gs_tc_invalidate_env_of(this), off.bp(), off.bw(), off.psm(), r.v, target, keep, fbmsk);
	}
	void InvalidateLocalMem(const GSOffset& off, const GSVector4i& r, bool full_flush = false)
	{
		gs_tc_sync_local_mem(this, off.bp(), off.bw(), off.psm(), r.v, full_flush);
	}
	void FlushParkedRect(const GSOffset& off, const GSVector4i& r) { gs_tc_flush_parked_rect(this, off.bp(), off.bw(), off.psm(), r.v); }
	bool Move(u32 SBP, u32 SBW, u32 SPSM, int sx, int sy, u32 DBP, u32 DBW, u32 DPSM, int dx, int dy, int w, int h)
	{
		return gs_tc_move(gs_tc_move_env_of(this), SBP, SBW, SPSM, sx, sy, DBP, DBW, DPSM, dx, dy, w, h);
	}
	bool MoveInTargets(u32 SBP, u32 SBW, u32 SPSM, int sx, int sy, u32 DBP, u32 DBW, u32 DPSM, int dx, int dy, int w, int h)
	{
		return gs_tc_move_in_targets(gs_tc_move_env_of(this), SBP, SBW, SPSM, sx, sy, DBP, DBW, DPSM, dx, dy, w, h);
	}
};
#define g_texture_cache (static_cast<RefTC*>(g_tc))

/* the renderer's own, through the C view; the state's through GSState */
#define REF_SELF GSState& S = *static_cast<GSState*>(&r_->gs); (void)S;
typedef GSState::GSUploadQueue GSUploadQueue;
#define s_n gs_state_n
#define DrawTransfers() S.DrawTransfers()
#define DrawTransferCount() S.DrawTransferCount()
#define MoveBase() S.MoveBase()
#define m_mem S.m_mem
#define m_env S.m_env
#define m_mv (r_->hw.m_mv)
#define AsC() r_

static void ref_invalidate_video_mem_(gs_renderer_hw* r_, const GIFRegBITBLTBUF& BITBLTBUF, const GSVector4i& r)
{
	REF_SELF
	// This is gross, but if the EE write loops, we need to split it on the 2048 border.
	GSVector4i rect = r;
	bool loop_h = false;
	bool loop_w = false;
	if (r.w > 2048)
	{
		rect.w = 2048;
		loop_h = true;
	}
	if (r.z > 2048)
	{
		rect.z = 2048;
		loop_w = true;
	}
	if (loop_h || loop_w)
	{
		g_texture_cache->InvalidateVideoMem(m_mem.GetOffset(BITBLTBUF.DBP, BITBLTBUF.DBW, BITBLTBUF.DPSM), rect);
		if (loop_h)
		{
			rect.y = 0;
			rect.w = r.w - 2048;
		}
		if (loop_w)
		{
			rect.x = 0;
			rect.z = r.z - 2048;
		}
		g_texture_cache->InvalidateVideoMem(m_mem.GetOffset(BITBLTBUF.DBP, BITBLTBUF.DBW, BITBLTBUF.DPSM), rect);
	}
	else
		g_texture_cache->InvalidateVideoMem(m_mem.GetOffset(BITBLTBUF.DBP, BITBLTBUF.DBW, BITBLTBUF.DPSM), r);
}

static void ref_invalidate_local_mem_(gs_renderer_hw* r_, const GIFRegBITBLTBUF& BITBLTBUF, const GSVector4i& r, bool clut)
{
	REF_SELF
	/* A CLUT loads from local memory too. */
	g_texture_cache->FlushParkedRect(m_mem.GetOffset(BITBLTBUF.SBP, BITBLTBUF.SBW, BITBLTBUF.SPSM), r);

	/* A palette the GPU palette path takes is read from its target there;
	 * any other load reads local memory, which takes the target's data
	 * below like any read. */
	if (clut)
		return;

	const GSUploadQueue* const transfers = DrawTransfers();
	bool skip = false;
	// If the EE write overlaps the readback and was done since the last draw, there's no need to read it back.
	// Dog's life does this.
	for (u32 i = DrawTransferCount(); i-- > 0;)
	{
		const GSUploadQueue* const iter = &transfers[i];

		if (!(iter->draw == s_n && BITBLTBUF.SBP == iter->blit.DBP && iter->blit.DPSM == BITBLTBUF.SPSM && r.eq(iter->rect)))
			continue;

		g_texture_cache->InvalidateVideoMem(m_mem.GetOffset(BITBLTBUF.SBP, BITBLTBUF.SBW, BITBLTBUF.SPSM), r);
		skip = true;
		break;
	}

	if (!skip)
	{
		const bool recursive_copy = (BITBLTBUF.SBP == BITBLTBUF.DBP) && (m_env.TRXDIR.XDIR == 2);
		g_texture_cache->InvalidateLocalMem(m_mem.GetOffset(BITBLTBUF.SBP, BITBLTBUF.SBW, BITBLTBUF.SPSM), r, recursive_copy);
	}
}

extern "C" void ref_move(gs_renderer_hw* r_)
{
	REF_SELF
	if (m_mv && m_mv(AsC()))
	{
		// Handled by HW hack.
		return;
	}

	if (m_env.TRXDIR.XDIR == 3)
		return;

	const int sx = m_env.TRXPOS.SSAX;
	const int sy = m_env.TRXPOS.SSAY;
	const int dx = m_env.TRXPOS.DSAX;
	const int dy = m_env.TRXPOS.DSAY;

	const int w = m_env.TRXREG.RRW;
	const int h = m_env.TRXREG.RRH;

	/* A move between targets happens there: a copy within a format, or
	 * element by element when it changes format or moves parts of words. */
	if (g_texture_cache->Move(m_env.BITBLTBUF.SBP, m_env.BITBLTBUF.SBW, m_env.BITBLTBUF.SPSM, sx, sy,
			m_env.BITBLTBUF.DBP, m_env.BITBLTBUF.DBW, m_env.BITBLTBUF.DPSM, dx, dy, w, h) ||
		g_texture_cache->MoveInTargets(m_env.BITBLTBUF.SBP, m_env.BITBLTBUF.SBW, m_env.BITBLTBUF.SPSM, sx, sy,
			m_env.BITBLTBUF.DBP, m_env.BITBLTBUF.DBW, m_env.BITBLTBUF.DPSM, dx, dy, w, h))
	{
		m_env.TRXDIR.XDIR = 3;
		// Handled entirely in TC, no need to update local memory.
		return;
	}

	MoveBase();
}

extern "C" void ref_invalidate_video_mem(gs_renderer_hw* r, const GIFRegBITBLTBUF* b, const int rc[4])
{
	ref_invalidate_video_mem_(r, *b, GSVector4i(rc[0], rc[1], rc[2], rc[3]));
}
extern "C" void ref_invalidate_local_mem(gs_renderer_hw* r, const GIFRegBITBLTBUF* b, const int rc[4], bool clut)
{
	ref_invalidate_local_mem_(r, *b, GSVector4i(rc[0], rc[1], rc[2], rc[3]), clut);
}
