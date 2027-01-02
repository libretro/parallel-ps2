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

/* What the hardware renderer does at a vsync and what it shows
 * (GSRendererHW::VSync, GetOutput, GetFeedbackOutput, and the texture
 * cache's LookupDisplayTarget and SyncSubTargetsForDisplay, as they were
 * in C++): the draw transfers kept, the cache aged, the picture of each
 * read circuit and of the feedback write. tests/gshwoutput holds these
 * to that C++. */

#include "common/Pcsx2Defs.h"
#include <string.h>
#include <memalign.h>

#include "GSRendererHWState.h"
#include "GSTCCache.h"
#include "GSTCCreate.h"
#include "GSTCDisplay.h"
#include "GSTCInvalidate.h"
#include "GSTCLookup.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSPresent.h"
#include "../../GSPsm.h"
#include "../../../../patch_manager/ridge_racer_v/render.h"

/* --- the display's target ------------------------------------------------ */

static void hwo_update(void* ctx, gs_tc_target* t)
{
	(void)ctx;
	gs_tc_target_update(t, false);
}

/* The display's target at TEX0 (Ridge Racer V's where its patch draws),
 * made for the feedback write when missing */
static gs_tc_target* hwo_display_target(gs_tc* tc, GIFRegTEX0 TEX0, const int size[2], float scale, bool is_feedback)
{
	static const int hwo_zero_rect[4] = {0, 0, 0, 0};
	gs_tc_lookup_args a;
	gs_tc_target* rt;
	u32 bp;

	if (!GSConfig.RR5DisplayWidth)
		return gs_tc_lookup_display_target(gs_tc_create_env_of(tc), TEX0, size, scale, is_feedback,
			GSConfig.PreloadFrameWithGSData);

	/* Ridge Racer V draws its picture where the patch puts it: found
	 * there, at its physical base, and made there for the feedback write */
	bp = rr5_render_texture_base(TEX0.U64, GSConfig.RR5DisplayWidth);
	TEX0.TBP0 = bp & 0x3fffu;
	memset(&a, 0, sizeof(a));
	a.TEX0           = TEX0;
	a.base_block     = bp;
	a.vm_bytes       = tc->host.mem->m_vm_bytes;
	a.size[0]        = size[0];
	a.size[1]        = size[1];
	a.scale          = scale;
	a.type           = GS_TC_RENDER_TARGET;
	a.used           = true;
	a.is_frame       = true;
	a.preload        = true;
	a.preserve_rgb   = true;
	a.preserve_alpha = true;
	rt = gs_tc_find_target(gs_tc_lookup_env_of(tc), &a);
	if (rt || !is_feedback)
		return rt;
	if (tc->host.mem->m_vm_bytes == 2u * VM_SIZE)
		return gs_tc_new_target_at(gs_tc_create_env_of(tc), TEX0, size, size, scale, GS_TC_RENDER_TARGET, true, 0, true,
			true, true, hwo_zero_rect, NULL, bp, tc->host.mem->m_vm_bytes);
	return gs_tc_new_target(gs_tc_create_env_of(tc), TEX0, size, size, scale, GS_TC_RENDER_TARGET, true, 0, true, true,
		true, hwo_zero_rect, NULL);
}

/* The targets inside it brought up to date for showing */
static void hwo_sync_sub_targets(gs_tc* tc, gs_tc_target* rt)
{
	gs_tc_sync_sub_targets(&tc->dst[GS_TC_RENDER_TARGET], rt, hwo_update, tc);
}

/* --- the vsync ----------------------------------------------------------- */

void gs_hw_vsync(gs_renderer_hw* r, u32 field, bool registers_written, bool idle_frame)
{
	struct gs_state* const gs = &r->gs;

	if (!idle_frame)
	{
		/* Draws very recently: the transfers they might still take from
		 * stay (Rocky Legend's menu FMVs). From the last, the first older
		 * than fifty draws goes, and everything before it. */
		if (gs_state_last_transfer_draw_n > (gs_state_n - 5))
		{
			const gs_upload_queue* const transfers = gs_state_draw_transfers(gs);
			u32 i;
			for (i = (u32)gs->m_draw_transfers.count; i-- > 0;)
			{
				if ((gs_state_n - transfers[i].draw) > 50)
				{
					gs_array_erase_front(&gs->m_draw_transfers, i + 1);
					break;
				}
			}
		}
		/* Otherwise all go, unless two or fewer: two frames may still be
		 * uploading (PCSX2/pcsx2 183fdbb) */
		else if (gs->m_draw_transfers.count > 2)
			gs->m_draw_transfers.count = 0;

		gs_tc_inc_age(g_tc);
	}

	if (g_tc->hash.memory_usage > 1024u * 1024u * 1024u)
	{
		gs_tc_remove_all(g_tc, true, false, true);
		gs_device_purge_pool(g_gs_device_c);
		GSConfig.TexturePreloading = GS_PRELOAD_PARTIAL;
	}

	r->hw.m_skip        = 0;
	r->hw.m_skip_offset = 0;

	gs_present_vsync(&gs->m_present, field, registers_written, idle_frame);
	r->hw.m_display_after_load = false;
}

/* --- the PS1 driver's 24-bit picture -------------------------------------- */

extern gs_lm_psm gs_lm_psm_table[64];

/* PSGPU24 is three bytes a pixel packed into 16-bit memory. Nothing draws
 * in it - the PS1 driver uploads a movie's frame and points a circuit at
 * it - so there is no target to find: the picture is read out of local
 * memory, as the software renderer reads its own, from the block the
 * display starts in, into a texture kept for it. Native size whatever the upscale (the merge takes each picture at
 * its own scale), made when the display's size changes and not per frame,
 * and read straight into its mapped memory where the backend maps it.
 * Alpha is the display's 0x80. */
void gs_hw_gpu24_release(gs_renderer_hw* r)
{
	gs_hw_state* const h = &r->hw;
	if (h->m_gpu24_tex)
		h->m_gpu24_tex->m_ops->free(h->m_gpu24_tex);
	h->m_gpu24_tex = NULL;
	memalign_free(h->m_gpu24_row);
	h->m_gpu24_row      = NULL;
	h->m_gpu24_row_size = 0;
}

static GS_TC_TEX* hwo_gpu24_output(gs_renderer_hw* r, gs_pcrtc_display* fb, int fb_h, float* scale)
{
	gs_hw_state* const h         = &r->hw;
	gs_local_memory* const lm    = GS_STATE_LM(&r->gs);
	const gs_psm_attr* const psm = &gs_psm[PSGPU24];
	const int w                  = (int)fb->FBW * 64;
	const int off_x              = (fb->framebufferRect.x & 0x7ff) & ~(psm->bs.x - 1);
	const int off_y              = (fb->framebufferRect.y & 0x7ff) & ~(psm->bs.y - 1);
	const int pitch              = w * 4;
	const size_t row_size        = (size_t)pitch * (size_t)psm->bs.y;
	const gs_offset off          = gs_offset_make(&psm->info, (u32)fb->FBP << 5, (u32)fb->FBW, PSGPU24);
	gs_texture_rect rc;
	gs_texture_map m;
	GIFRegTEXA texa;
	gs_texture* tex;
	int rd[4], y0, y, mapped;

	/* (a picture wrapping at 2048 is not one the PS1 driver's 1024 by 512
	 * memory can hold) */
	if (fb_h <= 0 || off_x + w > 2048 || off_y + fb_h > 2048)
		return NULL;

	/* What the PS1 driver drew over the picture's memory is in render
	 * targets, not in local memory, which still holds what was there
	 * before (a movie's frame does not always cover its last row). Read
	 * back once, like for a game that reads its own drawing; the targets
	 * are then told the memory under them is what counts, so the frames
	 * that follow find none to read back. */
	{
		const u32 sbp = (u32)fb->FBP << 5;
		int rc[4];
		rc[0] = off_x;
		rc[1] = off_y;
		rc[2] = off_x + (((w * 3 + 1) / 2 + psm->bs.x - 1) & ~(psm->bs.x - 1));
		rc[3] = off_y + ((fb_h + psm->bs.y - 1) & ~(psm->bs.y - 1));
		if (rc[2] > 2048)
			rc[2] = 2048;
		if (rc[3] > 2048)
			rc[3] = 2048;
		gs_tc_sync_local_mem(g_tc, sbp, (u32)fb->FBW, PSMCT16, rc, false);
		gs_tc_invalidate_write(gs_tc_invalidate_env_of(g_tc), sbp, (u32)fb->FBW, PSMCT16, rc, true, NULL, 0);
	}

	if (row_size > h->m_gpu24_row_size)
	{
		memalign_free(h->m_gpu24_row);
		h->m_gpu24_row      = (u8*)memalign_alloc(32, row_size);
		h->m_gpu24_row_size = h->m_gpu24_row ? row_size : 0;
		if (!h->m_gpu24_row)
			return NULL;
	}
	if (!gs_device_resize_render_target(g_gs_device_c, &h->m_gpu24_tex, w, fb_h, false, false, false))
		return NULL;
	tex = h->m_gpu24_tex;

	texa.U64 = 0;
	texa.TA0 = 0x80;
	texa.TA1 = 0x80;

	rc.left   = 0;
	rc.top    = 0;
	rc.right  = w;
	rc.bottom = fb_h;
	mapped    = tex->m_ops->map(tex, &m, &rc, 0);

	/* The read is by whole block rows: those the picture covers go
	 * straight to the mapped texture, and the one it ends inside (or all
	 * of them, for a texture that does not map) by way of a row's room. */
	y0 = 0;
	if (mapped)
	{
		y0 = (fb_h / psm->bs.y) * psm->bs.y;
		if (y0 > 0)
		{
			rd[0] = off_x; rd[1] = off_y; rd[2] = off_x + w; rd[3] = off_y + y0;
			gs_lm_psm_table[PSGPU24].rtx(lm, &off, rd, m.bits, m.pitch, &texa);
		}
	}
	for (; y0 < fb_h; y0 += psm->bs.y)
	{
		const int rows = fb_h - y0 < psm->bs.y ? fb_h - y0 : psm->bs.y;
		rd[0] = off_x; rd[1] = off_y + y0; rd[2] = off_x + w; rd[3] = off_y + y0 + psm->bs.y;
		gs_lm_psm_table[PSGPU24].rtx(lm, &off, rd, h->m_gpu24_row, pitch, &texa);
		if (mapped)
		{
			for (y = 0; y < rows; y++)
				memcpy(m.bits + (size_t)(y0 + y) * m.pitch, h->m_gpu24_row + (size_t)y * pitch, (size_t)pitch);
		}
		else
		{
			rc.top    = y0;
			rc.bottom = y0 + rows;
			tex->m_ops->update(tex, &rc, h->m_gpu24_row, pitch, 0);
		}
	}
	if (mapped)
		tex->m_ops->unmap(tex);

	/* The texture starts at the block the display starts in, where a
	 * target's starts at its buffer's first row: what the merge reads of
	 * it is the display's rectangle from there. */
	fb->framebufferRect.x -= off_x;
	fb->framebufferRect.z -= off_x;
	fb->framebufferRect.y -= off_y;
	fb->framebufferRect.w -= off_y;

	*scale = 1.0f;
	return (GS_TC_TEX*)tex;
}

/* --- what is shown ------------------------------------------------------- */

GS_TC_TEX* gs_hw_get_output(gs_renderer_hw* r, int i, float* scale, int* y_offset)
{
	struct gs_state* const gs = &r->gs;
	gs_hw_state* const h      = &r->hw;
	const int index           = i >= 0 ? i : 1;
	gs_pcrtc_display* const fb = &gs->PCRTCDisplays.PCRTCDisplays[index];
	const gs_point fb_size    = gs_pcrtc_framebuffer_size(&gs->PCRTCDisplays, i);
	GIFRegTEX0 TEX0;
	gs_tc_target* rt;
	int sz[2], delta;

	/* Broken or half-made setups, probably ignored on the console, but
	 * trouble here */
	if (!(fb->framebufferRect.x < fb->framebufferRect.z && fb->framebufferRect.y < fb->framebufferRect.w)
		|| fb->FBW == 0 || fb_size.x < 0 || fb_size.y < 0)
		return NULL;

	gs_pcrtc_remove_framebuffer_offset(&gs->PCRTCDisplays, i);

	memset(&TEX0, 0, sizeof(TEX0));
	TEX0.TBP0 = fb->FBP << 5;
	TEX0.TBW  = fb->FBW;
	TEX0.PSM  = fb->PSM;

	h->m_vr_output_tex[index] = NULL;

	/* (PS1 mode: the one circuit it shows with) */
	if (TEX0.PSM == PSGPU24)
		return hwo_gpu24_output(r, fb, fb_size.y, scale);

	sz[0] = fb_size.x;
	sz[1] = fb_size.y;
	rt    = hwo_display_target(g_tc, TEX0, sz, gs_renderer_hw_texture_scale_factor(r), h->m_display_after_load);
	if (!rt)
		return NULL;

	gs_tc_target_update(rt, false);
	hwo_sync_sub_targets(g_tc, rt);
	*scale = rt->m_scale;

	h->m_vr_output_tex[index]   = rt->m_texture;
	h->m_vr_output_bp[index]    = rt->m_base_block;
	h->m_vr_output_scale[index] = rt->m_scale;

	delta = (int)((GSConfig.RR5DisplayWidth ? rr5_render_texture_base(TEX0.U64, GSConfig.RR5DisplayWidth) : (u32)TEX0.TBP0)
		- rt->m_base_block);
	if (delta > 0 && fb->FBW != 0)
	{
		const int pages   = delta >> 5u;
		const int y_pages = pages / (int)fb->FBW;
		*y_offset = y_pages * gs_psm[fb->PSM].pgs.y;
	}
	return rt->m_texture;
}

GS_TC_TEX* gs_hw_get_feedback_output(gs_renderer_hw* r, float* scale)
{
	struct gs_state* const gs = &r->gs;
	const int index           = gs->m_regs->EXTBUF.FBIN & 1;
	const gs_point fb_size    = gs_pcrtc_framebuffer_size(&gs->PCRTCDisplays, index);
	GIFRegTEX0 TEX0;
	gs_tc_target* rt;
	int sz[2];

	memset(&TEX0, 0, sizeof(TEX0));
	TEX0.TBP0 = gs->m_regs->EXTBUF.EXBP;
	TEX0.TBW  = gs->m_regs->EXTBUF.EXBW;
	TEX0.PSM  = gs->PCRTCDisplays.PCRTCDisplays[index].PSM;

	sz[0] = fb_size.x;
	sz[1] = fb_size.y;
	rt    = hwo_display_target(g_tc, TEX0, sz, gs_renderer_hw_texture_scale_factor(r), true);
	if (!rt)
		return NULL;

	gs_tc_target_update(rt, false);
	*scale = rt->m_scale;
	return rt->m_texture;
}
