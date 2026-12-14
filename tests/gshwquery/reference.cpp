/* SPDX-License-Identifier: LGPL-3.0+ */
/* The C++ that GSRendererHWQuery.c replaces, as GSRendererHW.cpp had it,
 * kept as it was: the bodies are the class's, made free functions of the
 * C state, their members its fields; the GSState helpers they call
 * (GetAlphaMinMax, IsOpaque, TrianglesAreQuads) are GSState.h's, over the
 * same C, and the class's own predicates they call are the ones here. */
#include "common/Pcsx2Defs.h"
#include "common/MathUtils.h"
#include "GS/GSVector.h"
#include "GS/GSUtil.h"
#include "GS/GSLocalMemory.h"
#include "GS/Renderers/HW/GSRendererHWState.h"

enum ClearType
{
	NotClear = 0,
	NormalClear,
	ClearWithDraw
};

/* GSState.h's, on the C state */
static GSVertexTrace::VertexAlpha& ref_alpha_min_max(gs_renderer_hw* r)
{
	if (!r->gs.m_vt.m_alpha.valid)
	{
		const gs_draw_query q = gs_state_draw_query(&r->gs);
		gs_draw_calc_alpha_min_max(&q, 0, GS_INVALID_ALPHA_MINMAX);
	}
	return r->gs.m_vt.m_alpha;
}
static bool ref_is_opaque(gs_renderer_hw* r)
{
	const gs_draw_query q = gs_state_draw_query(&r->gs);
	return gs_draw_is_opaque(&q);
}
static bool ref_triangles_are_quads(gs_renderer_hw* r)
{
	const gs_draw_query q = gs_state_draw_query(&r->gs);
	return gs_draw_triangles_are_quads(&q, false);
}

extern "C" bool ref_is_rt_written(gs_renderer_hw* r);
extern "C" bool ref_are_any_pixels_discarded(gs_renderer_hw* r);

#define m_vertex (r->gs.m_vertex)
#define m_index (r->gs.m_index)
#define PRIM (r->gs.PRIM)
#define m_vt (r->gs.m_vt)
#define m_context (r->gs.m_context)
#define m_draw_env (r->gs.m_draw_env)
#define m_mem (r->gs.m_mem)
#define m_cached_ctx (r->hw.m_cached_ctx)

extern "C" bool ref_is_rt_written(gs_renderer_hw* r)
{
	const GIFRegTEST TEST = m_cached_ctx.TEST;
	const bool only_z_written = (TEST.ATE && TEST.ATST == ATST_NEVER && TEST.AFAIL == AFAIL_ZB_ONLY);
	if (only_z_written)
		return false;

	const u32 written_bits = (~m_cached_ctx.FRAME.FBMSK & GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk);
	const GIFRegALPHA ALPHA = m_context->ALPHA;
	return (
			   // A not masked
			   (written_bits & 0xFF000000u) != 0) ||
		   (
			   // RGB not entirely masked
			   ((written_bits & 0x00FFFFFFu) != 0) &&
			   // RGB written through no-blending, or blend result being non-zero
			   (!PRIM->ABE || // not blending
				   ALPHA.D != 1 || // additive to Cs
				   (ALPHA.A != ALPHA.B && // left side is not zero
					   (ALPHA.C == 1 || // multiply by Ad
						   (ALPHA.C == 2 && ALPHA.FIX != 0) || // multiply by 0
						   (ALPHA.C == 0 && ref_alpha_min_max(r).max != 0)))));
}

extern "C" bool ref_is_depth_always_passing(gs_renderer_hw* r)
{
	const u32 max_z = (0xFFFFFFFF >> (GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].fmt * 8));
	const int check_index = m_vt.m_primclass == GS_SPRITE_CLASS ? 1 : 0;
	// Depth is always pass/fail (no read) and write are discarded.
	return (!m_cached_ctx.TEST.ZTE || m_cached_ctx.TEST.ZTST <= ZTST_ALWAYS) ||
		// Depth test will always pass
		(m_cached_ctx.TEST.ZTST == ZTST_GEQUAL && m_vt.m_eq.z && pcsx2_min_u(m_vertex.buff[check_index].XYZ.Z, max_z) == max_z);
}

extern "C" bool ref_is_using_cs_in_blend(gs_renderer_hw* r)
{
	const GIFRegALPHA ALPHA = m_context->ALPHA;
	const bool blend_zero = (ALPHA.A == ALPHA.B || (ALPHA.C == 2 && ALPHA.FIX == 0) || (ALPHA.C == 0 && ref_alpha_min_max(r).max == 0));
	return (PRIM->ABE && ((ALPHA.IsUsingCs() && !blend_zero) || m_context->ALPHA.D == 0));
}

extern "C" bool ref_is_using_as_in_blend(gs_renderer_hw* r)
{
	return (PRIM->ABE && m_context->ALPHA.IsUsingAs() && ref_alpha_min_max(r).max != 0);
}

extern "C" bool ref_channels_shared_tex0_frame(gs_renderer_hw* r)
{
	if (!ref_is_rt_written(r) && !m_cached_ctx.TEST.DATE)
		return false;
	return GSUtil::GetChannelMask(m_cached_ctx.FRAME.PSM, m_cached_ctx.FRAME.FBMSK) & GSUtil::GetChannelMask(m_cached_ctx.TEX0.PSM);
}

extern "C" bool ref_is_tbp_frame_or_z(gs_renderer_hw* r, u32 tbp, bool frame_only)
{
	const bool is_frame = (gs_frame_block_for_memory(&m_cached_ctx.FRAME, m_mem.m_vm_bytes) == tbp) && (GSUtil::GetChannelMask(m_cached_ctx.FRAME.PSM) & GSUtil::GetChannelMask(m_cached_ctx.TEX0.PSM));
	const bool is_z = (gs_zbuf_block_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes) == tbp) && (GSUtil::GetChannelMask(m_cached_ctx.ZBUF.PSM) & GSUtil::GetChannelMask(m_cached_ctx.TEX0.PSM));
	if (!is_frame && !is_z)
		return false;

	const u32 fm = m_cached_ctx.FRAME.FBMSK;
	const u32 zm = m_cached_ctx.ZBUF.ZMSK || m_cached_ctx.TEST.ZTE == 0 ? 0xffffffff : 0;
	const u32 fm_mask = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk;

	const u32 max_z = (0xFFFFFFFF >> (GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].fmt * 8));
	const bool no_rt = (!ref_is_rt_written(r) && !m_cached_ctx.TEST.DATE);
	const bool no_ds = (
						   // Depth is always pass/fail (no read) and write are discarded.
						   (zm != 0 && m_cached_ctx.TEST.ZTST <= ZTST_ALWAYS) ||
						   // Depth test will always pass
						   (zm != 0 && m_cached_ctx.TEST.ZTST == ZTST_GEQUAL && m_vt.m_eq.z && pcsx2_min_u(m_vertex.buff[0].XYZ.Z, max_z) == max_z) ||
						   // Depth will be written through the RT
						   (!no_rt && m_cached_ctx.FRAME.FBP == gs_zbuf_page_for_memory(&m_cached_ctx.ZBUF, m_mem.m_vm_bytes) && !PRIM->TME && zm == 0 && (fm & fm_mask) == 0 && m_cached_ctx.TEST.ZTE)) ||
					   // No color or Z being written.
					   (no_rt && zm != 0);

	// Relying a lot on the optimizer here... I don't like it.
	return (is_frame && !no_rt) || (is_z && !no_ds && !frame_only);
}

extern "C" bool ref_are_any_pixels_discarded(gs_renderer_hw* r)
{
	return ((m_draw_env->SCANMSK.MSK & 2) || // skipping rows
			(m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.AFAIL != AFAIL_FB_ONLY) || // testing alpha (might discard some pixels)
			m_cached_ctx.TEST.DATE); // reading alpha
}

extern "C" bool ref_is_discarding_dst_color(gs_renderer_hw* r)
{
	return ((!PRIM->ABE || ref_is_opaque(r) || m_context->ALPHA.IsBlack()) && // no blending or writing black
			!ref_are_any_pixels_discarded(r) && (m_cached_ctx.FRAME.FBMSK & GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk) == 0); // no channels masked
}

extern "C" bool ref_is_discarding_dst_rgb(gs_renderer_hw* r)
{
	return ((!PRIM->ABE || ref_is_opaque(r) || m_context->ALPHA.IsBlack() || !m_context->ALPHA.IsCdInBlend()) && // no blending or writing black
			((m_cached_ctx.FRAME.FBMSK & GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk) & 0xFFFFFFu) == 0); // RGB isn't masked
}

extern "C" bool ref_is_discarding_dst_alpha(gs_renderer_hw* r)
{
	return ((!PRIM->ABE || m_context->ALPHA.C != 1) && // not using Ad
		((m_cached_ctx.FRAME.FBMSK & GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk) & 0xFF000000u) == 0) && // alpha isn't masked
		(!m_cached_ctx.TEST.ATE || !(m_cached_ctx.TEST.ATST == ATST_NEVER && m_cached_ctx.TEST.AFAIL == AFAIL_RGB_ONLY && m_cached_ctx.FRAME.PSM == PSMCT32)); // No alpha test or no rbg only
}

extern "C" int ref_constant_direct_write_mem_clear(gs_renderer_hw* r)
{
	const bool direct_draw = (m_vt.m_primclass == GS_SPRITE_CLASS) || (((m_index.tail % 6) == 0 && ref_triangles_are_quads(r)) && m_vt.m_primclass == GS_TRIANGLE_CLASS);
	// Constant Direct Write without texture/test/blending (aka a GS mem clear)
	if (direct_draw && !PRIM->TME // Direct write
		&& !(m_draw_env->SCANMSK.MSK & 2) && !m_cached_ctx.TEST.ATE // no alpha test
		&& !m_cached_ctx.TEST.DATE // no destination alpha test
		&& (!m_cached_ctx.TEST.ZTE || m_cached_ctx.TEST.ZTST == ZTST_ALWAYS) // no depth test
		&& (m_vt.m_eq.rgba == 0xFFFF || m_vertex.next == 2) // constant color write
		&& (!PRIM->FGE || m_vt.m_min.p.w == 255.0f)) // No fog effect
	{
		if ((PRIM->ABE && !m_context->ALPHA.IsOpaque()) || (m_cached_ctx.FRAME.FBMSK & GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk))
			return ClearWithDraw;
		return NormalClear;
	}
	return NotClear;
}

extern "C" u32 ref_constant_clear_color(gs_renderer_hw* r)
{
	// Take the vertex colour, but check if the blending would make it black.
	const u32 vert_index = (m_vt.m_primclass == GS_TRIANGLE_CLASS) ? 2 : 1;
	u32 vert_color = m_vertex.buff[m_index.buff[vert_index]].RGBAQ.U32[0];
	if (PRIM->ABE && m_context->ALPHA.IsBlack())
		vert_color &= 0xFF000000u;

	// 24-bit format? Otherwise, FBA sets the high bit in alpha.
	const u32 cfmt = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmt;
	if (cfmt == 1)
		vert_color &= 0xFFFFFFu;
	else
		vert_color |= m_context->FBA.FBA << 31;

	// Apply mask for 16-bit formats.
	if (cfmt == 2)
		vert_color &= 0x80F8F8F8u;

	return vert_color;
}

extern "C" u32 ref_constant_clear_depth(gs_renderer_hw* r)
{
	const u32 max_z = (0xFFFFFFFF >> (GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].fmt * 8));
	return pcsx2_min_u(m_vertex.buff[1].XYZ.Z, max_z);
}

extern "C" bool ref_is_really_dithered(gs_renderer_hw* r)
{
	// Must have dither on, not disabled in config, and using 16-bit.
	const GSDrawingEnvironment* env = m_draw_env;
	if (!env->DTHE.DTHE || GSConfig.Dithering == 0 || GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmt != 2)
		return false;

	// Dithering is still on, but if the matrix is all-zero, it has no effect.
	if ((env->DIMX.U64 & UINT64_C(0x7777777777777777)) == 0)
		return false;

	return true;
}
