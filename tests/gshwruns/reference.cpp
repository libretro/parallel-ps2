/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWRuns.c replaces (CanDrawRuns, RefreshRunsCopy,
 * RenderRuns, RenderRunsInPlace, CopyWholeTargetForRuns), as
 * GSRendererHW.cpp had them at f59e974c3, kept as they were: the bodies
 * made free functions of the C state, their members its fields; the
 * device through its inline wrappers over the C device (driver.c's
 * stand-ins). RenderRuns' segment counter, r there, is r_seg here (r is
 * the renderer). */
#include <string.h>
#include <math.h>
#include "common/Pcsx2Defs.h"
#include "GS/GSVector.h"
#include "GS/GSLocalMemory.h"
#include "GS/Renderers/HW/GSRendererHWState.h"
#include "GS/Renderers/Common/GSDevice.h"

#define PRIM (r->gs.PRIM)
#define m_vt (r->gs.m_vt)
#define m_index (r->gs.m_index)
#define m_mem (r->gs.m_mem)
#define m_context (r->gs.m_context)
#define m_af_seg_start (r->gs.m_af_seg_start)
#define m_af_seg_count (r->gs.m_af_seg_count)
#define m_cached_ctx (r->hw.m_cached_ctx)
#define m_conf (r->hw.m_conf)
#define m_runs_conf (r->hw.m_runs_conf)
#define m_runs_copy (r->hw.m_runs_copy)
#define m_runs_index (r->hw.m_runs_index)
#define m_runs_index_cap (r->hw.m_runs_index_cap)
#define m_runs_prims (r->hw.m_runs_prims)
#define m_runs_n_gs (r->hw.m_runs_n_gs)
#define m_runs_groups (r->hw.m_runs_groups)
#define m_runs_groups_cap (r->hw.m_runs_groups_cap)
#define m_runs_rt_size (r->hw.m_runs_rt_size)
#define m_runs_rt_scale (r->hw.m_runs_rt_scale)
#define m_runs_direct (r->hw.m_runs_direct)
#define m_oi (r->hw.m_oi)
#define m_gsc (r->hw.m_gsc)

extern "C" void ref_refresh_runs_copy(gs_renderer_hw* r, u32 vmin, u32 vmax);
extern "C" bool ref_render_runs_in_place(gs_renderer_hw* r);
extern "C" bool ref_copy_whole_target_for_runs(gs_renderer_hw* r);

static bool runs_overlap(const GSVector4i& a, const GSVector4i& b)
{
	return a.x < b.z && b.x < a.z && a.y < b.w && b.y < a.w;
}

extern "C" bool ref_can_draw_runs(gs_renderer_hw* r)
{
	const GSDrawingContext* ctx = m_context;
	const GS_PRIM_CLASS pc = m_vt.m_primclass;

	if (!PRIM->TME || (pc != GS_SPRITE_CLASS && pc != GS_TRIANGLE_CLASS))
		return false;
	if (ctx->TEX0.TBP0 != gs_frame_block_for_memory(&ctx->FRAME, m_mem.m_vm_bytes) || ctx->TEX0.PSM != ctx->FRAME.PSM || ctx->TEX0.TBW != ctx->FRAME.FBW)
		return false;
	if ((ctx->TEX0.PSM != PSMCT32 && ctx->TEX0.PSM != PSMCT24) || ctx->FRAME.FBMSK != 0)
		return false;
	if (!ctx->ZBUF.ZMSK && gs_zbuf_block_for_memory(&ctx->ZBUF, m_mem.m_vm_bytes) == ctx->TEX0.TBP0)
		return false;
	if (m_oi || m_gsc || GSConfig.UserHacks_CPUSpriteRenderBW != 0)
		return false;
	/* The batch's primitives, which RenderRuns holds the draw's against. */
	m_runs_n_gs = (pc == GS_SPRITE_CLASS) ? 2u : 3u;
	m_runs_prims = m_index.tail / m_runs_n_gs;
	return true;
}

extern "C" void ref_refresh_runs_copy(gs_renderer_hw* r, u32 vmin, u32 vmax)
{
	const GSVertex* v;
	const float tw = static_cast<float>(1 << m_cached_ctx.TEX0.TW);
	const float th = static_cast<float>(1 << m_cached_ctx.TEX0.TH);
	float u, t, q;
	float umin = 1e30f, vmn = 1e30f, umax = -1e30f, vmx = -1e30f;
	bool whole = false;
	GSVector4i rect;
	u32 i;

	for (i = vmin; i <= vmax && !whole; i++)
	{
		v = &m_runs_conf.verts[i];
		if (PRIM->FST)
		{
			u = static_cast<float>(v->U) / 16.0f;
			t = static_cast<float>(v->V) / 16.0f;
		}
		else
		{
			q = v->RGBAQ.Q;
			if (!(q != 0.0f))
			{
				whole = true;
				break;
			}
			u = v->ST.S / q * tw;
			t = v->ST.T / q * th;
		}
		if (!(u >= 0.0f && t >= 0.0f && u <= tw && t <= th))
			whole = true;
		umin = pcsx2_min_f(umin, u);
		umax = pcsx2_max_f(umax, u);
		vmn = pcsx2_min_f(vmn, t);
		vmx = pcsx2_max_f(vmx, t);
	}

	if (whole)
		rect = m_runs_copy.range;
	else
		rect = GSVector4i(static_cast<int>(floorf(umin)) - 1, static_cast<int>(floorf(vmn)) - 1,
			static_cast<int>(ceilf(umax)) + 1, static_cast<int>(ceilf(vmx)) + 1).rintersect(m_runs_copy.range);
	if (rect.rempty())
		return;

	g_gs_device->StretchRect(m_runs_copy.src,
		GSVector4(rect) / GSVector4(m_runs_copy.src_size).xyxy(), m_runs_copy.dst,
		(GSVector4(rect) - GSVector4(m_runs_copy.offset).xyxy()) * m_runs_copy.scale, ShaderConvert::COPY, false);
}

extern "C" bool ref_render_runs_in_place(gs_renderer_hw* r)
{
	const u32 ipp = m_conf.indices_per_prim;
	const u32 prims = m_conf.nindices / ipp;
	const bool expand = (m_conf.vs.expand != GSHWDrawConfig::VSExpand::None);
	const u32 per = expand ? ((m_conf.vs.expand == GSHWDrawConfig::VSExpand::Point) ? 1u : 2u) : ipp;
	const bool blend_reads = m_conf.require_full_barrier || m_conf.drawlist != nullptr;
	const float ofx = static_cast<float>(m_context->XYOFFSET.OFX);
	const float ofy = static_cast<float>(m_context->XYOFFSET.OFY);
	const float tw = static_cast<float>(1 << m_cached_ctx.TEX0.TW);
	const float th = static_cast<float>(1 << m_cached_ctx.TEX0.TH);
	const int pad = m_conf.sampler.biln ? 1 : 0;
	const GSVector4i whole = GSVector4i(0, 0, m_runs_rt_size.x, m_runs_rt_size.y);
	const GSVertex* v;
	GSVector4i rd, wr, group_rd, group_wr;
	float x, y, u, t, q;
	float xmin, ymin, xmax, ymax, umin, vmin, umax, vmax;
	bool all;
	u32 n = 0, p, j, vi;

	if (m_conf.colclip_mode != GSHWDrawConfig::ColClipMode::NoModify || m_conf.alpha_second_pass.enable ||
		m_conf.destination_alpha == GSHWDrawConfig::DestinationAlphaMode::PrimIDTracking)
		return false;
	if (m_runs_groups_cap < prims)
		return false;

	group_rd = GSVector4i::zero();
	group_wr = GSVector4i::zero();
	for (p = 0; p < prims; p++)
	{
		xmin = ymin = umin = vmin = 1e30f;
		xmax = ymax = umax = vmax = -1e30f;
		all = false;
		for (j = 0; j < per; j++)
		{
			vi = expand ? (p * per + j) : m_conf.indices[p * ipp + j];
			v = &m_conf.verts[vi];
			x = (static_cast<float>(v->XYZ.X) - ofx) / 16.0f;
			y = (static_cast<float>(v->XYZ.Y) - ofy) / 16.0f;
			xmin = pcsx2_min_f(xmin, x);
			xmax = pcsx2_max_f(xmax, x);
			ymin = pcsx2_min_f(ymin, y);
			ymax = pcsx2_max_f(ymax, y);
			if (PRIM->FST)
			{
				u = static_cast<float>(v->U) / 16.0f;
				t = static_cast<float>(v->V) / 16.0f;
			}
			else
			{
				q = v->RGBAQ.Q;
				if (!(q != 0.0f))
				{
					all = true;
					continue;
				}
				u = v->ST.S / q * tw;
				t = v->ST.T / q * th;
			}
			if (!(u >= 0.0f && t >= 0.0f && u <= tw && t <= th))
				all = true;
			umin = pcsx2_min_f(umin, u);
			umax = pcsx2_max_f(umax, u);
			vmin = pcsx2_min_f(vmin, t);
			vmax = pcsx2_max_f(vmax, t);
		}
		wr = GSVector4i(static_cast<int>(floorf(xmin)) - 1, static_cast<int>(floorf(ymin)) - 1,
			static_cast<int>(ceilf(xmax)) + 1, static_cast<int>(ceilf(ymax)) + 1);
		if (all)
			rd = whole;
		else
			rd = GSVector4i(static_cast<int>(floorf(umin)) - pad, static_cast<int>(floorf(vmin)) - pad,
				static_cast<int>(ceilf(umax)) + pad, static_cast<int>(ceilf(vmax)) + pad);
		if (runs_overlap(rd, wr))
			return false;
		if (n == 0 || runs_overlap(rd, group_wr) || runs_overlap(wr, group_rd) || (blend_reads && runs_overlap(wr, group_wr)))
		{
			m_runs_groups[n++] = 0;
			group_rd = rd;
			group_wr = wr;
		}
		else
		{
			group_rd = group_rd.runion(rd);
			group_wr = group_wr.runion(wr);
		}
		m_runs_groups[n - 1]++;
	}

	m_conf.drawlist = m_runs_groups;
	m_conf.drawlist_count = n;
	g_gs_device->RenderHW(m_conf);
	return true;
}

extern "C" bool ref_copy_whole_target_for_runs(gs_renderer_hw* r)
{
	GSTexture* const src = m_conf.rt;
	GSTexture* copy;

	if (!src)
		return false;
	copy = g_gs_device->CreateRenderTarget(src->GetWidth(), src->GetHeight(), src->GetFormat(), true);
	if (!copy)
		return false;
	g_gs_device->StretchRect(src, GSVector4::cxpr(0.0f, 0.0f, 1.0f, 1.0f), copy,
		GSVector4(0.0f, 0.0f, static_cast<float>(src->GetWidth()), static_cast<float>(src->GetHeight())),
		ShaderConvert::COPY, false);
	m_runs_copy.src = src;
	m_runs_copy.dst = copy;
	m_runs_copy.range = GSVector4i(0, 0, m_runs_rt_size.x, m_runs_rt_size.y);
	m_runs_copy.offset = GSVector4i::zero();
	m_runs_copy.src_size = m_runs_rt_size;
	m_runs_copy.scale = m_runs_rt_scale;
	m_conf.tex = copy;
	return true;
}

extern "C" void ref_render_runs(gs_renderer_hw* r)
{
	const u32 ipp = m_conf.indices_per_prim;
	const u32 prims = ipp ? (m_conf.nindices / ipp) : 0;
	const bool expand = (m_conf.vs.expand != GSHWDrawConfig::VSExpand::None);
	const u32 vpp = (m_conf.vs.expand == GSHWDrawConfig::VSExpand::Point) ? 1u : 2u;
	bool each, rebase;
	u32 r_seg, p0, p1, k, vmin, vmax;

	GSTexture* own_copy = nullptr;

	/* Every path of the draw's setup gives its primitives a fixed count of
	 * indices, or of vertices when the vertex shader expands them. */
	const bool shaped = ipp != 0 && prims * ipp == m_conf.nindices && (!expand || m_conf.nverts >= prims * vpp);

	if (m_runs_direct)
	{
		if (shaped && ref_render_runs_in_place(r))
			return;
		/* Read from a copy of the whole target after all, of its size, so
		 * the draw's texture setup holds for it as it is. */
		if (!ref_copy_whole_target_for_runs(r))
		{
			m_conf.tex = nullptr;
			m_conf.ps.tfx = 4;
			g_gs_device->RenderHW(m_conf);
			return;
		}
		own_copy = m_runs_copy.dst;
	}
	if (!shaped)
	{
		g_gs_device->RenderHW(m_conf);
		g_gs_device->Recycle(own_copy);
		return;
	}
	/* The draw kept the batch's primitives one for one, in order, so the
	 * runs are the batch's; otherwise its setup merged or split them, and
	 * every primitive is a run of its own, which sees every write before
	 * it as the GS does. */
	each = (prims != m_runs_prims);
	/* Indices rebased to the run's first vertex, so a run uploads only
	 * its own vertices; without the room for them, the run's slice of the
	 * draw's indices over all of its vertices. */
	rebase = !expand;
	if (m_runs_index_cap < m_conf.nindices)
		rebase = false;

	memcpy(&m_runs_conf, &m_conf, sizeof(m_runs_conf));
	p0 = 0;
	r_seg = 0;
	while (p0 < prims)
	{
		p1 = p0 + 1;
		if (!each)
		{
			p1 = prims;
			while (r_seg < m_af_seg_count)
			{
				k = m_af_seg_start[r_seg++] / m_runs_n_gs;
				if (k > p0)
				{
					p1 = (k < prims) ? k : prims;
					break;
				}
			}
		}
		/* Each run starts from the draw's config, which a run's
		 * RenderHW may have changed; the first starts from it already */
		if (p0 > 0)
			memcpy(&m_conf, &m_runs_conf, sizeof(m_conf));
		/* (the draw list counts runs of the whole draw) */
		m_conf.drawlist = nullptr;
		m_conf.drawlist_count = 0;
		m_conf.nindices = (p1 - p0) * ipp;
		if (expand)
		{
			/* Expanded in the vertex shader: the vertices in order, so
			 * many a primitive, and no index list. */
			vmin = p0 * vpp;
			vmax = p1 * vpp - 1;
		}
		else
		{
			vmin = m_runs_conf.indices[p0 * ipp];
			vmax = vmin;
			for (k = p0 * ipp; k < p1 * ipp; k++)
			{
				if (m_runs_conf.indices[k] < vmin)
					vmin = m_runs_conf.indices[k];
				if (m_runs_conf.indices[k] > vmax)
					vmax = m_runs_conf.indices[k];
			}
		}
		if (p0 > 0)
			ref_refresh_runs_copy(r, vmin, vmax);
		if (expand || rebase)
		{
			m_conf.verts = m_runs_conf.verts + vmin;
			m_conf.nverts = vmax - vmin + 1;
		}
		if (rebase && vmin != 0)
		{
			for (k = p0 * ipp; k < p1 * ipp; k++)
				m_runs_index[k - p0 * ipp] = static_cast<u16>(m_runs_conf.indices[k] - vmin);
			m_conf.indices = m_runs_index;
		}
		else if (!expand) /* (rebased to 0: the draw's own, lent) */
			m_conf.indices = m_runs_conf.indices + p0 * ipp;
		g_gs_device->RenderHW(m_conf);
		p0 = p1;
	}
	memcpy(&m_conf, &m_runs_conf, sizeof(m_conf));
	g_gs_device->Recycle(own_copy);
}
