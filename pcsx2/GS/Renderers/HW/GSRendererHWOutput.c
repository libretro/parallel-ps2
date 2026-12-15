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

#include "GSRendererHWState.h"
#include "GSTCCache.h"
#include "GSTCCreate.h"
#include "GSTCDisplay.h"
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
