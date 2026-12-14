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

/* A draw the game's fixes make themselves (GSRendererHW::BeginHLEHardwareDraw
 * and EndHLEHardwareDraw, as they were in C++): the whole of a rect of a
 * texture onto a target, as one quad, set up for the caller to change and
 * then drawn, the texture copied first where it is the target and cannot
 * be read in place. tests/gshwhle holds these to that C++. */

#include "common/Pcsx2Defs.h"
#include <string.h>

#include "GSRendererHWState.h"
#include "GSHWShuffle.h"
#include "../Common/GSDeviceBase.h"
#include "../Common/GSTextureBase.h"
#include "../../GSRegs.h"

/* The quad's vertices and indices: one HLE draw is in flight at a time,
 * the draw config being the renderer's one */
static union gs_vertex hwh_vertices[4];
static const u16 hwh_indices[6] = {0, 1, 2, 2, 1, 3};

static void hwh_vertex(int i, int x, int y)
{
	hwh_vertices[i].f.XYZ.X = (u16)x;
	hwh_vertices[i].f.XYZ.Y = (u16)y;
	hwh_vertices[i].f.U     = (u16)x;
	hwh_vertices[i].f.V     = (u16)y;
}

gs_hw_draw_config* gs_renderer_hw_begin_hle_draw(gs_renderer_hw* r, GS_TC_TEX* rt, GS_TC_TEX* ds, float rt_scale,
	GS_TC_TEX* tex, float tex_scale, const int unscaled_rect[4])
{
	gs_hw_draw_config* const config = &r->hw.m_conf;
	const gs_texture* const rt_or_ds = (const gs_texture*)(rt ? rt : ds);
	int fp_rect[4];
	int i;

	gs_hw_reset_states(r);

	/* nothing of the last draw left over */
	memset(&config->cb_vs, 0, sizeof(config->cb_vs));
	memset(&config->cb_ps, 0, sizeof(config->cb_ps));
	config->cb_ps.TA_MaxDepth_Af.z = 1.0f; /* no clamp (EmulateZbuffer) */

	for (i = 0; i < 4; i++)
		fp_rect[i] = (int)((u32)unscaled_rect[i] << 4);
	hwh_vertex(0, fp_rect[0], fp_rect[1]); /* top left */
	hwh_vertex(1, fp_rect[2], fp_rect[1]); /* top right */
	hwh_vertex(2, fp_rect[0], fp_rect[3]); /* bottom left */
	hwh_vertex(3, fp_rect[2], fp_rect[3]); /* bottom right */

	config->rt               = (gs_texture*)rt;
	config->ds               = (gs_texture*)ds;
	config->tex              = (gs_texture*)tex;
	config->pal              = NULL;
	config->indices          = hwh_indices;
	config->verts            = hwh_vertices;
	config->nverts           = 4;
	config->nindices         = 6;
	config->indices_per_prim = 3;
	config->drawlist         = NULL;
	config->drawlist_count   = 0;
	config->scissor.x        = 0;
	config->scissor.y        = 0;
	config->scissor.z        = rt_or_ds->m_size.x;
	config->scissor.w        = rt_or_ds->m_size.y;
	config->drawarea         = config->scissor;
	config->topology         = GS_HW_TOPOLOGY_TRIANGLE;
	config->blend.key        = 0;
	config->depth.key        = 0;
	config->depth.ztst       = ZTST_ALWAYS;
	config->colormask.key    = 0xF;
	config->colormask.wrgba  = 0xf;
	config->require_one_barrier  = false;
	config->require_full_barrier = false;
	config->destination_alpha    = GS_HW_DATE_OFF;
	config->datm                 = 0; /* DATM0 */
	config->line_expand          = false;
	config->alpha_second_pass.enable = false;
	config->vs.key    = 0;
	config->vs.tme    = tex != NULL;
	config->vs.iip    = 1;
	config->vs.fst    = 1;
	config->ps.key_lo = 0;
	config->ps.key_hi = 0;
	config->ps.tfx    = tex ? TFX_DECAL : TFX_NONE;
	config->ps.iip    = 1;
	config->ps.fst    = 1;

	if (tex)
	{
		const gs_texture* const t = (const gs_texture*)tex;
		config->cb_ps.WH.x = (float)t->m_size.x / tex_scale;
		config->cb_ps.WH.y = (float)t->m_size.y / tex_scale;
		config->cb_ps.WH.z = (float)t->m_size.x;
		config->cb_ps.WH.w = (float)t->m_size.y;
		config->cb_ps.STScale.x = 1.0f;
		config->cb_ps.STScale.y = 1.0f;
		config->cb_vs.texture_scale.x = (1.0f / 16.0f) / config->cb_ps.WH.x;
		config->cb_vs.texture_scale.y = (1.0f / 16.0f) / config->cb_ps.WH.y;
	}

	config->cb_vs.vertex_scale.x  = 2.0f * rt_scale / (rt_or_ds->m_size.x << 4);
	config->cb_vs.vertex_scale.y  = 2.0f * rt_scale / (rt_or_ds->m_size.y << 4);
	config->cb_vs.vertex_offset.x = -1.0f / rt_or_ds->m_size.x + 1.0f;
	config->cb_vs.vertex_offset.y = -1.0f / rt_or_ds->m_size.y + 1.0f;

	return config;
}

static int hwh_clamp(int v, int lo, int hi)
{
	v = v > lo ? v : lo;
	return v < hi ? v : hi;
}

void gs_renderer_hw_end_hle_draw(gs_renderer_hw* r, bool force_copy_on_hazard)
{
	gs_hw_draw_config* const config = &r->hw.m_conf;
	gs_device* const dev            = g_gs_device_c;
	gs_texture* copy                = NULL;

	if (config->tex && (config->tex == config->rt || config->tex == config->ds))
	{
		const gs_device_features* const features = &dev->m_features;

		if (!force_copy_on_hazard && config->tex == config->rt && features->texture_barrier)
		{
			/* the RT sampled 1:1 */
			config->require_one_barrier = !features->framebuffer_fetch;
			config->ps.tex_is_fb        = 1;
		}
		else if (!force_copy_on_hazard && config->tex == config->ds && !config->depth.zwe && features->test_and_sample_depth)
		{
			/* the depth buffer is safe to read */
		}
		else
		{
			/* A copy of the texture: the whole of it, read in every case
			 * this is used for. */
			gs_texture* const src = (config->tex == config->rt) ? config->rt : config->ds;
			gs_recti copy_rect, rect;
			copy = gs_device_create_texture(dev, src->m_size.x, src->m_size.y, 1, src->m_format, true);
			if (!copy)
				return;

			copy_rect.x = hwh_clamp(config->drawarea.x, 0, src->m_size.x);
			copy_rect.y = hwh_clamp(config->drawarea.y, 0, src->m_size.y);
			copy_rect.z = hwh_clamp(config->drawarea.z, 0, src->m_size.x);
			copy_rect.w = hwh_clamp(config->drawarea.w, 0, src->m_size.y);
			rect.x = 0;
			rect.y = 0;
			rect.z = copy_rect.z - copy_rect.x;
			rect.w = copy_rect.w - copy_rect.y;
			dev->m_ops->copy_rect(dev, src, copy, &rect, (u32)copy_rect.x, (u32)copy_rect.y);
			config->tex = copy;
		}
	}

	/* no second colour where dual source blending is not used */
	config->ps.no_color  = !config->rt;
	config->ps.no_color1 = !config->rt || !config->blend.enable
		|| (!GS_HW_BLEND_IS_DUAL_SOURCE(config->blend.src_factor) && !GS_HW_BLEND_IS_DUAL_SOURCE(config->blend.dst_factor));

	dev->m_ops->render_hw(dev, (struct GSHWDrawConfig*)(void*)config);

	if (copy)
		gs_device_recycle(dev, copy);
}
