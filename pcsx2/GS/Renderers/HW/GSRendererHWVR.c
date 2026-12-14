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

/* The depth the VR eyes are drawn with (GSRendererHW::VRColorDrawn,
 * VRColorAge, VRDepthDrawn, GetVRDepth, as they were in C++): which depth
 * buffer each frame buffer was last drawn with, when each frame buffer was
 * last drawn, a snapshot of a depth buffer about to be begun again, and
 * for the picture shown, the depth of the frame it is of. tests/gshwvr
 * holds these to that C++. */

#include "common/Pcsx2Defs.h"
#include <string.h>

#include "GSRendererHWState.h"
#include "GSTCCache.h"
#include "GSTCSurface.h"
#include "GSTCTargetFind.h"
#include "../Common/GSDeviceBase.h"
#include "../../GSLocalMemory.h"

extern gs_lm_psm gs_lm_psm_table[64];

/* The Z of a depth format, as a fraction of what it holds */
static float hwvr_z_scale(u32 zpsm)
{
	switch (gs_lm_psm_table[zpsm].attr.trbpp)
	{
		case 16: return 1.0f / 65536.0f;
		case 24: return 1.0f / 16777216.0f;
		default: break;
	}
	return 1.0f / 4294967296.0f;
}

void gs_hw_vr_color_drawn(gs_renderer_hw* r, u32 fbp)
{
	gs_hw_vr_frame_buffer* slot = &r->hw.m_vr_frame_buffers[0];
	int i;
	for (i = 0; i < GS_HW_VR_FRAME_BUFFERS; i++)
	{
		gs_hw_vr_frame_buffer* f = &r->hw.m_vr_frame_buffers[i];
		if (f->age && f->fbp == fbp)
		{
			slot = f;
			break;
		}
		if (f->age < slot->age)
			slot = f;
	}
	slot->fbp = fbp;
	slot->age = ++r->hw.m_vr_age;
}

u32 gs_hw_vr_color_age(const gs_renderer_hw* r, u32 fbp)
{
	int i;
	for (i = 0; i < GS_HW_VR_FRAME_BUFFERS; i++)
	{
		if (r->hw.m_vr_frame_buffers[i].age && r->hw.m_vr_frame_buffers[i].fbp == fbp)
			return r->hw.m_vr_frame_buffers[i].age;
	}
	return 0;
}

void gs_hw_vr_depth_drawn(gs_renderer_hw* r, u32 fbp, u32 zbp, u32 zpsm)
{
	gs_hw_state* h       = &r->hw;
	gs_hw_vr_pair* pair  = NULL;
	gs_hw_vr_pair* oldest = &h->m_vr_pairs[0];
	int i;
	for (i = 0; i < GS_HW_VR_DEPTH_PAIRS; i++)
	{
		gs_hw_vr_pair* p = &h->m_vr_pairs[i];
		if (p->valid && p->zbp == zbp)
		{
			pair = p;
			break;
		}
		if (!p->valid || (oldest->valid && p->age < oldest->age))
			oldest = p;
	}

	h->m_vr_age++;

	/* The first draw of a frame, or the first for another frame buffer,
	 * is about to clear or overwrite a complete drawing: keep it. A game
	 * at thirty frames a second shows the last frame for another vsync
	 * while it draws the next, from the clear on. */
	if (pair && (pair->fbp != fbp || pair->frame != h->m_vr_frame))
	{
		const gs_tc_target* ds = gs_tc_find_depth_target(g_tc->lists[1], zbp);
		if (ds && gs_device_vr_snapshot_depth(g_gs_device_c, (gs_texture*)ds->m_texture))
		{
			h->m_vr_snapshot       = *pair;
			h->m_vr_snapshot.age   = h->m_vr_age;
			h->m_vr_snapshot_scale = ds->m_scale;
		}
	}
	if (!pair)
		pair = oldest;

	pair->fbp   = fbp;
	pair->zbp   = zbp;
	pair->zpsm  = zpsm;
	pair->age   = h->m_vr_age;
	pair->frame = h->m_vr_frame;
	pair->valid = true;
}

bool gs_hw_get_vr_depth(gs_renderer_hw* r, gs_texture* color, gs_texture** depth, bool* encoded, float* z_scale)
{
	gs_hw_state* h             = &r->hw;
	const gs_hw_vr_pair* pair   = NULL;
	const gs_hw_vr_pair* latest = NULL;
	gs_device* const dev        = g_gs_device_c;
	const gs_tc_target* ds;
	bool have_snapshot, picture_older, live;
	float scale;
	u32 fbp;
	int i, c;

	/* one call a vsync: what is drawn from here is the next frame's */
	h->m_vr_frame++;

	c = (color == (gs_texture*)h->m_vr_output_tex[1]) ? 1 : (color == (gs_texture*)h->m_vr_output_tex[0]) ? 0 : -1;
	if (c < 0 || !color)
		return false;

	fbp   = h->m_vr_output_bp[c];
	scale = h->m_vr_output_scale[c];

	/* The depth buffer the frame buffer was last drawn with; failing
	 * that, the one drawn with last of all. A frame buffer no depth was
	 * drawn with is most often the scene copied there to be shown,
	 * through a blur, a filter or a trail pass, and its depth is that of
	 * the scene, in its own buffer, at the same place. */
	for (i = 0; i < GS_HW_VR_DEPTH_PAIRS; i++)
	{
		const gs_hw_vr_pair* p = &h->m_vr_pairs[i];
		if (!p->valid)
			continue;
		if (p->fbp == fbp)
			pair = p;
		if (!latest || p->age > latest->age)
			latest = p;
	}
	if (!pair)
		pair = latest;
	if (!pair)
		return false;

	/* The snapshot is the drawing the buffer held before it was begun
	 * again. Where the picture shown was last drawn before that, the
	 * picture is of the frame the snapshot is of; where after, of the
	 * frame the buffer holds now. */
	have_snapshot = h->m_vr_snapshot.valid && h->m_vr_snapshot.zbp == pair->zbp && h->m_vr_snapshot_scale == scale
		&& dev->m_vr_snapshot;
	picture_older = have_snapshot && gs_hw_vr_color_age(r, fbp) < h->m_vr_snapshot.age;

	ds   = gs_tc_find_depth_target(g_tc->lists[1], pair->zbp);
	live = ds && ds->m_scale == scale && ds->m_texture
		&& ((const gs_texture*)ds->m_texture)->m_state == GS_TEXSTATE_DIRTY;

	if (live && !picture_older)
	{
		*depth   = (gs_texture*)ds->m_texture;
		*encoded = false;
		*z_scale = hwvr_z_scale(pair->zpsm);
		return true;
	}
	if (have_snapshot)
	{
		*depth   = dev->m_vr_snapshot;
		*encoded = true;
		*z_scale = hwvr_z_scale(h->m_vr_snapshot.zpsm);
		return true;
	}
	return false;
}
