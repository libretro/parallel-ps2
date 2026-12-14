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

/* A batch of auto-flushed draws reading their own target, drawn as one
 * (GSRendererHW::CanDrawRuns, RenderRuns, RenderRunsInPlace,
 * RefreshRunsCopy, CopyWholeTargetForRuns, as they were in C++): in place
 * in groups behind texture barriers where no primitive of a group reads
 * what another writes; else from a copy of the target, run by run, the
 * copy refreshed before each run over the texels it reads. Each run takes
 * only its own vertices, its indices rebased onto them; a run reading
 * nothing an earlier run wrote reads the copy as it is, unrefreshed.
 * tests/gshwruns holds these to that C++, and every refresh left out to
 * texels no run before it wrote. */

#include "common/Pcsx2Defs.h"
#include <string.h>

#include "GSRendererHWState.h"
#include "GSTCSurface.h"
#include "../Common/GSDeviceBase.h"
#include "../../gs_rect.h"
#include "../../gs_cvt.h"

/* (a texture's own size and format, past its GSTexture) */
#define HWR_TEX(t) ((gs_texture*)(t))

bool gs_hw_can_draw_runs(gs_renderer_hw* r)
{
	struct gs_state* s           = &r->gs;
	const gs_drawing_context* ctx = s->m_context;
	const GS_PRIM_CLASS pc       = s->m_vt.m_primclass;
	const u32 vm                 = GS_STATE_LM(s)->m_vm_bytes;

	if (!s->PRIM->TME || (pc != GS_SPRITE_CLASS && pc != GS_TRIANGLE_CLASS))
		return false;
	if (ctx->TEX0.TBP0 != gs_frame_block_for_memory(&ctx->FRAME, vm) || ctx->TEX0.PSM != ctx->FRAME.PSM
		|| ctx->TEX0.TBW != ctx->FRAME.FBW)
		return false;
	if ((ctx->TEX0.PSM != PSMCT32 && ctx->TEX0.PSM != PSMCT24) || ctx->FRAME.FBMSK != 0)
		return false;
	if (!ctx->ZBUF.ZMSK && gs_zbuf_block_for_memory(&ctx->ZBUF, vm) == ctx->TEX0.TBP0)
		return false;
	if (r->hw.m_oi || r->hw.m_gsc || GSConfig.UserHacks_CPUSpriteRenderBW != 0)
		return false;
	/* the batch's primitives, which the draw's are held against */
	r->hw.m_runs_n_gs  = (pc == GS_SPRITE_CLASS) ? 2u : 3u;
	r->hw.m_runs_prims = s->m_index.tail / r->hw.m_runs_n_gs;
	return true;
}

/* A vertex's texel: false when outside the texture or with no Q (the
 * whole is read) */
static bool hwr_texel(const gs_renderer_hw* r, const union gs_vertex* v, float tw, float th, float* u, float* t)
{
	if (r->gs.PRIM->FST)
	{
		*u = (float)v->f.U / 16.0f;
		*t = (float)v->f.V / 16.0f;
	}
	else
	{
		const float q = v->f.RGBAQ.Q;
		if (!(q != 0.0f))
			return false;
		*u = v->f.ST.S / q * tw;
		*t = v->f.ST.T / q * th;
	}
	return true;
}

/* The copy given the target's texels in rect (unscaled), as they are */
static void hwr_copy_rect(const gs_hw_runs_copy* cp, const gs_recti* rect)
{
	const gs_recti* offset = (const gs_recti*)&cp->offset;
	gs_device* const dev   = g_gs_device_c;
	gs_rectf src, dst;
	src.x = (float)rect->x / (float)cp->src_size.x;
	src.y = (float)rect->y / (float)cp->src_size.y;
	src.z = (float)rect->z / (float)cp->src_size.x;
	src.w = (float)rect->w / (float)cp->src_size.y;
	dst.x = ((float)rect->x - (float)offset->x) * cp->scale;
	dst.y = ((float)rect->y - (float)offset->y) * cp->scale;
	dst.z = ((float)rect->z - (float)offset->x) * cp->scale;
	dst.w = ((float)rect->w - (float)offset->y) * cp->scale;
	dev->m_ops->stretch_rect(dev, HWR_TEX(cp->src), &src, HWR_TEX(cp->dst), &dst, GS_SHADER_CONVERT_COPY, false);
}

/* Whether two unscaled rects share a texel */
static bool hwr_overlap(const gs_recti* a, const gs_recti* b)
{
	return a->x < b->z && b->x < a->z && a->y < b->w && b->y < a->w;
}

/* The copy refreshed over the texels vertices [vmin, vmax] read; when
 * written is given (what the batch's runs drew since the copy was made),
 * only if they read some of it: elsewhere the copy holds what the target
 * does already */
static void hwr_refresh(gs_renderer_hw* r, u32 vmin, u32 vmax, const gs_recti* written)
{
	const gs_hw_runs_copy* cp = &r->hw.m_runs_copy;
	const float tw            = (float)(1 << r->hw.m_cached_ctx.TEX0.TW);
	const float th            = (float)(1 << r->hw.m_cached_ctx.TEX0.TH);
	const gs_recti* range     = (const gs_recti*)&cp->range;
	float u = 0.0f, t = 0.0f;
	float umin = 1e30f, vmn = 1e30f, umax = -1e30f, vmx = -1e30f;
	bool whole = false;
	gs_recti rect;
	u32 i;

	for (i = vmin; i <= vmax && !whole; i++)
	{
		if (!hwr_texel(r, &r->hw.m_runs_conf.verts[i], tw, th, &u, &t))
		{
			whole = true;
			break;
		}
		if (!(u >= 0.0f && t >= 0.0f && u <= tw && t <= th))
			whole = true;
		umin = pcsx2_min_f(umin, u);
		umax = pcsx2_max_f(umax, u);
		vmn  = pcsx2_min_f(vmn, t);
		vmx  = pcsx2_max_f(vmx, t);
	}

	/* the texels read, a texel out, inside what was copied */
	if (whole)
		rect = *range;
	else
	{
		const int x0 = (int)gs_floorf(umin) - 1, y0 = (int)gs_floorf(vmn) - 1;
		const int x1 = (int)gs_ceilf(umax) + 1, y1 = (int)gs_ceilf(vmx) + 1;
		rect.x = pcsx2_min_i(pcsx2_max_i(x0, range->x), range->z);
		rect.y = pcsx2_min_i(pcsx2_max_i(y0, range->y), range->w);
		rect.z = pcsx2_min_i(pcsx2_max_i(x1, range->x), range->z);
		rect.w = pcsx2_min_i(pcsx2_max_i(y1, range->y), range->w);
	}
	if (!(rect.x < rect.z && rect.y < rect.w))
		return;
	if (written && !hwr_overlap(&rect, written))
		return;

	hwr_copy_rect(cp, &rect);
}

void gs_hw_refresh_runs_copy(gs_renderer_hw* r, u32 vmin, u32 vmax)
{
	hwr_refresh(r, vmin, vmax, NULL);
}

/* What vertices [vmin, vmax] draw can write, a pixel out (unscaled) */
static void hwr_written(const gs_renderer_hw* r, const union gs_vertex* v, u32 vmin, u32 vmax, gs_recti* out)
{
	const float ofx = (float)r->gs.m_context->XYOFFSET.OFX;
	const float ofy = (float)r->gs.m_context->XYOFFSET.OFY;
	float xmin = 1e30f, ymin = 1e30f, xmax = -1e30f, ymax = -1e30f;
	u32 i;
	for (i = vmin; i <= vmax; i++)
	{
		const float x = ((float)v[i].f.XYZ.X - ofx) / 16.0f;
		const float y = ((float)v[i].f.XYZ.Y - ofy) / 16.0f;
		xmin = pcsx2_min_f(xmin, x);
		xmax = pcsx2_max_f(xmax, x);
		ymin = pcsx2_min_f(ymin, y);
		ymax = pcsx2_max_f(ymax, y);
	}
	out->x = (int)gs_floorf(xmin) - 1;
	out->y = (int)gs_floorf(ymin) - 1;
	out->z = (int)gs_ceilf(xmax) + 1;
	out->w = (int)gs_ceilf(ymax) + 1;
}

/* a's bounds widened over b's */
static void hwr_union(gs_recti* a, const gs_recti* b)
{
	a->x = pcsx2_min_i(a->x, b->x);
	a->y = pcsx2_min_i(a->y, b->y);
	a->z = pcsx2_max_i(a->z, b->z);
	a->w = pcsx2_max_i(a->w, b->w);
}

bool gs_hw_render_runs_in_place(gs_renderer_hw* r)
{
	gs_hw_draw_config* conf = &r->hw.m_conf;
	const u32 ipp           = conf->indices_per_prim;
	const u32 prims         = conf->nindices / ipp;
	const bool expand       = conf->vs.expand != GS_HW_VS_EXPAND_NONE;
	const u32 per           = expand ? ((conf->vs.expand == GS_HW_VS_EXPAND_POINT) ? 1u : 2u) : ipp;
	const bool blend_reads  = conf->require_full_barrier || conf->drawlist != NULL;
	const float ofx         = (float)r->gs.m_context->XYOFFSET.OFX;
	const float ofy         = (float)r->gs.m_context->XYOFFSET.OFY;
	const float tw          = (float)(1 << r->hw.m_cached_ctx.TEX0.TW);
	const float th          = (float)(1 << r->hw.m_cached_ctx.TEX0.TH);
	const int pad           = conf->sampler.biln ? 1 : 0;
	gs_recti rd, wr, group_rd, group_wr;
	gs_device* const dev    = g_gs_device_c;
	u32 n = 0, p, j, vi;

	if (conf->colclip_mode != GS_HW_COLCLIP_NO_MODIFY || conf->alpha_second_pass.enable
		|| conf->destination_alpha == GS_HW_DATE_PRIMID)
		return false;
	if (r->hw.m_runs_groups_cap < prims)
		return false;

	memset(&group_rd, 0, sizeof(group_rd));
	memset(&group_wr, 0, sizeof(group_wr));
	for (p = 0; p < prims; p++)
	{
		float xmin = 1e30f, ymin = 1e30f, umin = 1e30f, vmin = 1e30f;
		float xmax = -1e30f, ymax = -1e30f, umax = -1e30f, vmax = -1e30f;
		bool all = false;
		for (j = 0; j < per; j++)
		{
			const union gs_vertex* v;
			float x, y, u = 0.0f, t = 0.0f;
			vi = expand ? (p * per + j) : conf->indices[p * ipp + j];
			v  = &conf->verts[vi];
			x  = ((float)v->f.XYZ.X - ofx) / 16.0f;
			y  = ((float)v->f.XYZ.Y - ofy) / 16.0f;
			xmin = pcsx2_min_f(xmin, x);
			xmax = pcsx2_max_f(xmax, x);
			ymin = pcsx2_min_f(ymin, y);
			ymax = pcsx2_max_f(ymax, y);
			if (!hwr_texel(r, v, tw, th, &u, &t))
			{
				all = true;
				continue;
			}
			if (!(u >= 0.0f && t >= 0.0f && u <= tw && t <= th))
				all = true;
			umin = pcsx2_min_f(umin, u);
			umax = pcsx2_max_f(umax, u);
			vmin = pcsx2_min_f(vmin, t);
			vmax = pcsx2_max_f(vmax, t);
		}
		/* the pixels written, a pixel out; the texels read, a texel out
		 * when filtered (the whole target past the texture) */
		wr.x = (int)gs_floorf(xmin) - 1;
		wr.y = (int)gs_floorf(ymin) - 1;
		wr.z = (int)gs_ceilf(xmax) + 1;
		wr.w = (int)gs_ceilf(ymax) + 1;
		if (all)
		{
			rd.x = 0;
			rd.y = 0;
			rd.z = r->hw.m_runs_rt_size.x;
			rd.w = r->hw.m_runs_rt_size.y;
		}
		else
		{
			rd.x = (int)gs_floorf(umin) - pad;
			rd.y = (int)gs_floorf(vmin) - pad;
			rd.z = (int)gs_ceilf(umax) + pad;
			rd.w = (int)gs_ceilf(vmax) + pad;
		}
		if (hwr_overlap(&rd, &wr))
			return false;
		if (n == 0 || hwr_overlap(&rd, &group_wr) || hwr_overlap(&wr, &group_rd) || (blend_reads && hwr_overlap(&wr, &group_wr)))
		{
			r->hw.m_runs_groups[n++] = 0;
			group_rd = rd;
			group_wr = wr;
		}
		else
		{
			hwr_union(&group_rd, &rd);
			hwr_union(&group_wr, &wr);
		}
		r->hw.m_runs_groups[n - 1]++;
	}

	conf->drawlist       = r->hw.m_runs_groups;
	conf->drawlist_count = n;
	dev->m_ops->render_hw(dev, (struct GSHWDrawConfig*)conf);
	return true;
}

/* The texels the whole draw reads, a texel out, when they can be bounded:
 * every vertex's texel in the texture, a plain clamp or repeat (a region
 * clamp or repeat reads anywhere) and the bounds clear of the texture's
 * edges (repeat wraps there, filtered); false when they cannot */
static bool hwr_read_union(gs_renderer_hw* r, gs_recti* out)
{
	const gs_hw_draw_config* conf = &r->hw.m_conf;
	const gs_hw_cached_ctx* c     = &r->hw.m_cached_ctx;
	const float tw                = (float)(1 << c->TEX0.TW);
	const float th                = (float)(1 << c->TEX0.TH);
	const bool expand             = conf->vs.expand != GS_HW_VS_EXPAND_NONE;
	const u32 n                   = expand ? conf->nverts : conf->nindices;
	float umin = 1e30f, vmin = 1e30f, umax = -1e30f, vmax = -1e30f;
	float u = 0.0f, t = 0.0f;
	u32 i;

	if (c->CLAMP.WMS >= CLAMP_REGION_CLAMP || c->CLAMP.WMT >= CLAMP_REGION_CLAMP || conf->ps.wms >= CLAMP_REGION_CLAMP
		|| conf->ps.wmt >= CLAMP_REGION_CLAMP || conf->ps.region_rect || n == 0)
		return false;
	for (i = 0; i < n; i++)
	{
		const union gs_vertex* v = &conf->verts[expand ? i : conf->indices[i]];
		if (!hwr_texel(r, v, tw, th, &u, &t) || !(u >= 0.0f && t >= 0.0f && u <= tw && t <= th))
			return false;
		umin = pcsx2_min_f(umin, u);
		umax = pcsx2_max_f(umax, u);
		vmin = pcsx2_min_f(vmin, t);
		vmax = pcsx2_max_f(vmax, t);
	}
	out->x = (int)gs_floorf(umin) - 1;
	out->y = (int)gs_floorf(vmin) - 1;
	out->z = (int)gs_ceilf(umax) + 1;
	out->w = (int)gs_ceilf(vmax) + 1;
	return out->x >= 0 && out->y >= 0 && (float)out->z <= tw && (float)out->w <= th;
}

bool gs_hw_copy_whole_target_for_runs(gs_renderer_hw* r)
{
	gs_hw_draw_config* conf = &r->hw.m_conf;
	gs_hw_runs_copy* cp     = &r->hw.m_runs_copy;
	gs_texture* const src   = conf->rt;
	gs_device* const dev    = g_gs_device_c;
	gs_texture* copy;
	gs_rectf sr, dr;
	gs_recti rd;

	if (!src)
		return false;
	copy = gs_device_create_render_target(dev, src->m_size.x, src->m_size.y, src->m_format, true);
	if (!copy)
		return false;
	cp->src = (GS_TC_TEX*)src;
	cp->dst = (GS_TC_TEX*)copy;
	{
		gs_recti* range  = (gs_recti*)&cp->range;
		gs_recti* offset = (gs_recti*)&cp->offset;
		range->x = 0;
		range->y = 0;
		range->z = r->hw.m_runs_rt_size.x;
		range->w = r->hw.m_runs_rt_size.y;
		memset(offset, 0, sizeof(*offset));
	}
	cp->src_size = r->hw.m_runs_rt_size;
	cp->scale    = r->hw.m_runs_rt_scale;
	conf->tex    = copy;

	/* Of the target, what the draw reads, where that is bounded: the rest
	 * of the copy is never sampled. Else all of it. */
	if (hwr_read_union(r, &rd))
	{
		/* (inside the copy) */
		rd.z = pcsx2_min_i(rd.z, r->hw.m_runs_rt_size.x);
		rd.w = pcsx2_min_i(rd.w, r->hw.m_runs_rt_size.y);
		if (rd.x < rd.z && rd.y < rd.w)
			hwr_copy_rect(cp, &rd);
		return true;
	}
	sr.x = 0.0f;
	sr.y = 0.0f;
	sr.z = 1.0f;
	sr.w = 1.0f;
	dr.x = 0.0f;
	dr.y = 0.0f;
	dr.z = (float)src->m_size.x;
	dr.w = (float)src->m_size.y;
	dev->m_ops->stretch_rect(dev, src, &sr, copy, &dr, GS_SHADER_CONVERT_COPY, false);
	return true;
}

void gs_hw_render_runs(gs_renderer_hw* r)
{
	gs_hw_draw_config* conf     = &r->hw.m_conf;
	gs_hw_draw_config* saved    = &r->hw.m_runs_conf;
	const struct gs_state* s    = &r->gs;
	const u32 ipp               = conf->indices_per_prim;
	const u32 prims             = ipp ? (conf->nindices / ipp) : 0;
	const bool expand           = conf->vs.expand != GS_HW_VS_EXPAND_NONE;
	const u32 vpp               = (conf->vs.expand == GS_HW_VS_EXPAND_POINT) ? 1u : 2u;
	gs_device* const dev        = g_gs_device_c;
	gs_texture* own_copy        = NULL;
	/* every path of the draw's setup gives its primitives a fixed count
	 * of indices, or of vertices when the vertex shader expands them */
	const bool shaped = ipp != 0 && prims * ipp == conf->nindices && (!expand || conf->nverts >= prims * vpp);
	bool each, rebase;
	u32 seg, p0, p1, k, vmin, vmax;
	/* what the runs drew so far: the copy is behind the target there only */
	gs_recti written, run_wr;

	if (r->hw.m_runs_direct)
	{
		if (shaped && gs_hw_render_runs_in_place(r))
			return;
		/* from a copy of the whole target after all, of its size, so the
		 * draw's texture setup holds for it as it is */
		if (!gs_hw_copy_whole_target_for_runs(r))
		{
			conf->tex    = NULL;
			conf->ps.tfx = 4;
			dev->m_ops->render_hw(dev, (struct GSHWDrawConfig*)conf);
			return;
		}
		own_copy = HWR_TEX(r->hw.m_runs_copy.dst);
	}
	if (!shaped)
	{
		dev->m_ops->render_hw(dev, (struct GSHWDrawConfig*)conf);
		gs_device_recycle(dev, own_copy);
		return;
	}
	/* The draw kept the batch's primitives one for one, in order: the
	 * runs are the batch's; else its setup merged or split them, and
	 * every primitive is a run, seeing every write before it as the GS
	 * does */
	each = prims != r->hw.m_runs_prims;
	/* indices rebased to the run's first vertex, so a run uploads only
	 * its own vertices; without room for them, the run's slice of the
	 * draw's indices over all of its vertices */
	rebase = !expand && r->hw.m_runs_index_cap >= conf->nindices;

	memcpy(saved, conf, sizeof(*saved));
	memset(&written, 0, sizeof(written));
	p0  = 0;
	seg = 0;
	while (p0 < prims)
	{
		p1 = p0 + 1;
		if (!each)
		{
			p1 = prims;
			while (seg < s->m_af_seg_count)
			{
				k = s->m_af_seg_start[seg++] / r->hw.m_runs_n_gs;
				if (k > p0)
				{
					p1 = (k < prims) ? k : prims;
					break;
				}
			}
		}
		/* each run from the draw's config, which a run's RenderHW may have
		 * changed; the first from it already */
		if (p0 > 0)
			memcpy(conf, saved, sizeof(*conf));
		/* (the draw list counts runs of the whole draw) */
		conf->drawlist       = NULL;
		conf->drawlist_count = 0;
		conf->nindices       = (p1 - p0) * ipp;
		if (expand)
		{
			/* expanded in the vertex shader: the vertices in order, so
			 * many a primitive, no index list */
			vmin = p0 * vpp;
			vmax = p1 * vpp - 1;
		}
		else
		{
			vmin = saved->indices[p0 * ipp];
			vmax = vmin;
			for (k = p0 * ipp; k < p1 * ipp; k++)
			{
				if (saved->indices[k] < vmin)
					vmin = saved->indices[k];
				if (saved->indices[k] > vmax)
					vmax = saved->indices[k];
			}
		}
		if (p0 > 0)
			hwr_refresh(r, vmin, vmax, &written);
		if (expand || rebase)
		{
			conf->verts  = saved->verts + vmin;
			conf->nverts = vmax - vmin + 1;
		}
		if (rebase && vmin != 0)
		{
			for (k = p0 * ipp; k < p1 * ipp; k++)
				r->hw.m_runs_index[k - p0 * ipp] = (u16)(saved->indices[k] - vmin);
			conf->indices = r->hw.m_runs_index;
		}
		else if (!expand) /* (rebased to 0: the draw's own, lent) */
			conf->indices = saved->indices + p0 * ipp;
		dev->m_ops->render_hw(dev, (struct GSHWDrawConfig*)conf);
		hwr_written(r, saved->verts, vmin, vmax, &run_wr);
		if (p0 == 0)
			written = run_wr;
		else
			hwr_union(&written, &run_wr);
		p0 = p1;
	}
	memcpy(conf, saved, sizeof(*conf));
	gs_device_recycle(dev, own_copy);
}
