/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2021 PCSX2 Dev Team
 *
 *  PCSX2 is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU Lesser General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  PCSX2 is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with PCSX2.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

/* What the hardware renderer does with a transfer (GSRendererHW::
 * InvalidateVideoMem, InvalidateLocalMem and Move, as they were in C++):
 * the targets an EE write lands on, local memory brought up to date before
 * a read, and a move made between targets where it can be. tests/gshwtransfer
 * holds these to that C++. */

#include "common/Pcsx2Defs.h"

#include "GSRendererHWState.h"
#include "GSTCCache.h"
#include "GSTCInvalidate.h"
#include "GSTCMove.h"
#include "../../GSOffset.h"
#include "../../GSPsm.h"

/* A transfer's buffer as GSLocalMemory::GetOffset gives it: its width
 * whole pages of its format */
static u32 hwt_bw(u32 bp, u32 bw, u32 psm)
{
	const gs_offset o = gs_offset_make(&gs_psm[psm].info, bp, bw, psm);
	return gs_offset_bw(&o);
}

static void hwt_invalidate_write(u32 bp, u32 bw, u32 psm, const int rect[4])
{
	gs_tc_invalidate_write(gs_tc_invalidate_env_of(g_tc), bp, hwt_bw(bp, bw, psm), psm, rect, true, NULL, 0);
}

void gs_hw_invalidate_video_mem(gs_renderer_hw* r, const GIFRegBITBLTBUF* BITBLTBUF, const int rc[4])
{
	/* An EE write that loops is split on the 2048 border. */
	int rect[4];
	const bool loop_h = rc[3] > 2048;
	const bool loop_w = rc[2] > 2048;
	(void)r;

	rect[0] = rc[0];
	rect[1] = rc[1];
	rect[2] = loop_w ? 2048 : rc[2];
	rect[3] = loop_h ? 2048 : rc[3];
	hwt_invalidate_write(BITBLTBUF->DBP, BITBLTBUF->DBW, BITBLTBUF->DPSM, rect);
	if (!(loop_h || loop_w))
		return;

	if (loop_h)
	{
		rect[1] = 0;
		rect[3] = rc[3] - 2048;
	}
	if (loop_w)
	{
		rect[0] = 0;
		rect[2] = rc[2] - 2048;
	}
	hwt_invalidate_write(BITBLTBUF->DBP, BITBLTBUF->DBW, BITBLTBUF->DPSM, rect);
}

void gs_hw_invalidate_local_mem(gs_renderer_hw* r, const GIFRegBITBLTBUF* BITBLTBUF, const int rc[4], bool clut)
{
	struct gs_state* const gs = &r->gs;
	const u32 sbw = hwt_bw(BITBLTBUF->SBP, BITBLTBUF->SBW, BITBLTBUF->SPSM);
	const gs_upload_queue* const transfers = gs_state_draw_transfers(gs);
	u32 i;

	/* A CLUT loads from local memory too. */
	gs_tc_flush_parked_rect(g_tc, BITBLTBUF->SBP, sbw, BITBLTBUF->SPSM, rc);

	/* A palette the GPU palette path takes is read from its target there;
	 * any other load reads local memory, which takes the target's data
	 * below like any read. */
	if (clut)
		return;

	/* An EE write of just this, since the last draw: nothing to read
	 * back, the targets under it are what is stale (Dog's Life) */
	for (i = (u32)gs->m_draw_transfers.count; i-- > 0;)
	{
		const gs_upload_queue* const iter = &transfers[i];
		const gs_recti* const ir = (const gs_recti*)(const void*)&iter->rect;

		if (iter->draw == gs_state_n && BITBLTBUF->SBP == iter->blit.DBP && iter->blit.DPSM == BITBLTBUF->SPSM
			&& rc[0] == ir->x && rc[1] == ir->y && rc[2] == ir->z && rc[3] == ir->w)
		{
			gs_tc_invalidate_write(gs_tc_invalidate_env_of(g_tc), BITBLTBUF->SBP, sbw, BITBLTBUF->SPSM, rc, true, NULL, 0);
			return;
		}
	}

	gs_tc_sync_local_mem(g_tc, BITBLTBUF->SBP, sbw, BITBLTBUF->SPSM, rc,
		(BITBLTBUF->SBP == BITBLTBUF->DBP) && (gs->m_env.TRXDIR.XDIR == 2));
}

void gs_hw_move(gs_renderer_hw* r)
{
	struct gs_state* const gs = &r->gs;
	const GIFRegBITBLTBUF* const b = &gs->m_env.BITBLTBUF;
	int sx, sy, dx, dy, w, h;

	/* handled by the game's fix */
	if (r->hw.m_mv && r->hw.m_mv(r))
		return;

	if (gs->m_env.TRXDIR.XDIR == 3)
		return;

	sx = gs->m_env.TRXPOS.SSAX;
	sy = gs->m_env.TRXPOS.SSAY;
	dx = gs->m_env.TRXPOS.DSAX;
	dy = gs->m_env.TRXPOS.DSAY;
	w  = gs->m_env.TRXREG.RRW;
	h  = gs->m_env.TRXREG.RRH;

	/* A move between targets happens there: a copy within a format, or
	 * element by element when it changes format or moves parts of words.
	 * Done in the cache entirely, with no local memory to update. */
	if (gs_tc_move(gs_tc_move_env_of(g_tc), b->SBP, b->SBW, b->SPSM, sx, sy, b->DBP, b->DBW, b->DPSM, dx, dy, w, h)
		|| gs_tc_move_in_targets(gs_tc_move_env_of(g_tc), b->SBP, b->SBW, b->SPSM, sx, sy, b->DBP, b->DBW, b->DPSM, dx, dy, w, h))
	{
		gs->m_env.TRXDIR.XDIR = 3;
		return;
	}

	gs_state_move_base(gs);
}
